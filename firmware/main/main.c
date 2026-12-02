// SPDX-License-Identifier: GPL-3.0-or-later
// Bluetooth audio receiver: a classic ESP32 (no PSRAM) with a PCM5102A DAC on I2S. It works on its own; with Wi-Fi
// and MQTT set in secrets.h, Home Assistant switches it too. ESP-IDF with its configuration trimmed so Wi-Fi and
// Bluetooth audio fit in memory together (sdkconfig.defaults: Bluetooth Classic only, fewer Wi-Fi buffers).
//
// Its button (PIN_BUTTON): pressed briefly it plays or pauses the phone (AVRCP); held 3 s it goes into pairing mode
// (a rising tone; at the first start too). Phones paired before connect by themselves, and the last two are called
// back. Home Assistant switches it on or off (MQTT discovery): off = the phone dropped, invisible, no phone gets in;
// kept over a restart (on at first). Its Pairing switch does what holding the button does, and shows it. The phone's volume slider sets the receiver's volume (AVRCP absolute volume:
// the phone sends full scale, the receiver scales before the DAC). Audio goes through a ring buffer to its own I2S
// task (Wi-Fi's gaps don't reach the DAC; a packet is dropped when the phone's clock runs ahead).
// Updates: ../flash.sh pushes the image over HTTP (UPDATE_PASSWORD); a new version that doesn't reach MQTT (Wi-Fi,
// without a broker) on its first start is rolled back by the bootloader (only then: later crashes restart the same
// version). How it last started is the sensor "Status" (ok, crashed or rolled back; the crash summary and the failed
// version in its attributes). Free memory every 30 s on btrx/heap, and while playing how the audio buffer fared on
// btrx/buffer. Network settings and logins: secrets.h (see secrets.example.h).
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_core_dump.h"
#include "esp_event.h"
#include "esp_gap_bt_api.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "pcm.h"
#ifdef HAVE_NETWORK_SETTINGS
#include "secrets.h"  // (left out, or a setting left empty: no Wi-Fi, MQTT or updates over Wi-Fi)
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#endif
#ifndef MQTT_BROKER
#define MQTT_BROKER ""
#define MQTT_USER ""
#define MQTT_PASSWORD ""
#endif

#define NAME "Bluetooth Receiver"              // what phones see
#define HOST "bt-receiver"                     // network host name and MQTT client id
#define PIN_BCK 33                             // to the DAC's BCK, DIN, LCK (its SCK is grounded on the board)
#define PIN_DIN 26
#define PIN_LCK 14
#define TREBLE_HZ 4400                         // where that DAC board's output filter starts to cut (-3 dB), if it
                                               // cuts in the audible range (mine does); only used when the treble
                                               // correction is switched on
#define TREBLE_DEFAULT 0                       // 1: the treble correction is on until Home Assistant's switch says
                                               // otherwise (for a board with that fault and no Home Assistant)
#define PIN_BUTTON 23                          // push button to ground
#define RING (24 * 1024)                       // audio buffer: ~140 ms at 44.1 kHz
#define START (16 * 1024)                      // playing starts at this fill: ~90 ms, the longest a phone's packets
                                               // were seen to come late (btrx/buffer tells if a setup needs more)

static const char *TAG = "btrx";
static nvs_handle_t store;                     // what is kept over a restart (0: no storage, nothing kept)
static esp_mqtt_client_handle_t mqtt;
static volatile bool mqtt_up, enabled, connected, prefetching = true, confirmed, updating;
static bool on_trial;  // a new version's first start: confirmed once it's on MQTT
static esp_bd_addr_t peer;                     // the connected phone
static char phone[64];                         // its name ("" = none)
static char audio[56];                         // what it sends, e.g. "44.1 kHz joint stereo, 328 kbit/s" ("" = nothing yet)
static const char *status = "ok";             // how it last started: ok, crashed or rolled back
static char status_details[480];               // why, where it crashed, which version failed (JSON)
static RingbufHandle_t ring;
static volatile bool mono_pcm;
static volatile bool treble;                   // raise the treble the DAC board's output filter cuts (see pcm.h)
static treble_t tone;
static volatile uint32_t playing_rate = 44100;
static volatile bool tone_stale = true;        // the filter must start afresh (a new rate): the I2S task does it
static volatile int32_t gain = 32768;          // the phone's volume as a factor (32768 = full, as it comes)
static volatile bool stale;                    // the phone is gone: what it still sent isn't played (the I2S task
                                               // drops it: at the volume after it, it could be far too loud)
static volatile bool beep_due;                 // pairing mode's tone, once the phone is gone (the house task)
static uint8_t volume = 127;                    // ... as the phone sent it, 0..127
static volatile bool avrc_up, playing;          // the phone's remote control is connected; it's sending audio
static volatile int8_t phone_says = -1;         // the phone's own play state over AVRCP: 1 playing, 0 not, -1 unknown
static bool is_playing(void) {  // (the stream stops ~3 s late)
    int8_t says = phone_says;
    return says >= 0 ? says : playing;
}
static volatile TickType_t heard;              // when audio last came in
// how the audio buffer fared since the last report (btrx/buffer): chunks dropped at a full buffer, times it ran dry,
// stretches of ~5 ms the DAC got silence in mid-play, the buffer's lowest and highest fill in bytes, and the longest
// wait between two packets of audio
static volatile uint32_t lost, gaps, silent, least = RING, most, widest;
static RTC_NOINIT_ATTR uint32_t silent_restart; // SILENT: it restarted itself after being cut off (kept over a restart)
#define SILENT 0x5113a7u
static i2s_chan_handle_t tx;

static void pub(const char *topic, const char *data, bool retain) {
    if (mqtt_up) esp_mqtt_client_enqueue(mqtt, topic, data, 0, 1, retain, true);  // (queued: fine from any task)
}

// What Bluetooth's callbacks have to tell goes out from the house task: the MQTT client holds its lock while it
// writes to a stalled network (up to 10 s), and a callback waiting for that would hold up the audio it also carries.
static QueueHandle_t notes;         // diagnostics waiting to go out
static volatile bool state_changed;

static void debug(const char *fmt, ...) {  // diagnostics on btrx/debug (no entity uses it); dropped when 6 wait
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    xQueueSend(notes, msg, 0);
}

static void publish_state(void) { state_changed = true; }

// pairing mode: visible, new phones can pair; 2 minutes, or until a phone connects. Phones paired before connect
// whenever it's on (also while another plays: the newest wins).
static volatile TickType_t pairing_until;  // (0: closed)

static void send_state(void) {
    pub("btrx/bluetooth", enabled ? "ON" : "OFF", true);
    pub("btrx/phone", phone[0] ? phone : "-", true);
    pub("btrx/audio", audio[0] ? audio : "-", true);
    pub("btrx/playing", is_playing() ? "ON" : "OFF", true);
    pub("btrx/treble", treble ? "ON" : "OFF", true);
    pub("btrx/pairing", pairing_until ? "ON" : "OFF", true);
}

// ---- Bluetooth

static void update_visibility(void) {  // connectable while on and not updating; visible in pairing mode, none connected
    bool on = enabled && !updating;
    esp_bt_gap_set_scan_mode(on ? ESP_BT_CONNECTABLE : ESP_BT_NON_CONNECTABLE,
                             on && !connected && pairing_until ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
}

// the last two phones called back in turn, every 10 s for 2 minutes while none is connected: after switching on, and
// after a phone was lost (out of range; not when it disconnected itself). (It stays connectable meanwhile:
// sdkconfig's two links.)
static volatile TickType_t calling_until, called_at;  // (set by MQTT and Bluetooth, read by house_task; 0: none)
static esp_bd_addr_t calling_to;  // (the call under way, zero once it connected or failed; ponytail: written by the
                                  // house or MQTT task, read by Bluetooth's: a torn read only mistakes one call)

static size_t last_phones(esp_bd_addr_t last[2]) {  // most recent first; how many (0..2)
    size_t len = 2 * sizeof(esp_bd_addr_t);
    if (nvs_get_blob(store, "last", last, &len) != ESP_OK) len = 0;  // (an older version kept one: 6 bytes)
    return len / sizeof(esp_bd_addr_t);
}

static esp_err_t connect_to(esp_bd_addr_t address) {
    memcpy(calling_to, address, sizeof calling_to);
    esp_err_t err = esp_a2d_sink_connect(address);
    if (err != ESP_OK) memset(calling_to, 0, sizeof calling_to);
    return err;
}

static volatile unsigned turn;  // whose turn it is in a calling period: it starts with the most recent phone

static void call_back(void) {
    esp_bd_addr_t last[2];
    size_t n = last_phones(last);
    called_at = xTaskGetTickCount();
    if (!n) return;
    uint8_t *a = last[turn++ % n];
    debug("calling " ESP_BD_ADDR_STR " back: %s", ESP_BD_ADDR_HEX(a), esp_err_to_name(connect_to(a)));
}

static void call_in_10s(void) {  // a calling period whose first call the house task makes, in 10 s
    calling_until = (xTaskGetTickCount() + pdMS_TO_TICKS(120000)) | 1;  // (| 1: never 0 while on)
    called_at = xTaskGetTickCount();
    turn = 0;
}

static void calling(bool on) {
    calling_until = 0;
    if (!on) return;
    call_in_10s();
    if (!updating) call_back();  // (at once; during an update the air is the update's)
}

static void keep(const char *key, bool on) {  // a switch's state, kept: it comes back as it was
    nvs_set_u8(store, key, on);
    nvs_commit(store);
}

static void set_enabled(bool on) {
    enabled = on;
    if (!on) pairing_until = 0;
    keep("on", on);
    update_visibility();
    if (!on && connected) esp_a2d_sink_disconnect(peer);
    calling(on && !connected && !pairing_until);  // (not into pairing mode: a phone coming back would end it)
    publish_state();
}

// the button held 3 s, or Home Assistant's switch: the phone dropped, visible for new phones (on, if it was off)
static void pairing(void) {
    pairing_until = (xTaskGetTickCount() + pdMS_TO_TICKS(120000)) | 1;  // (| 1: never 0 while open)
    if (!enabled) set_enabled(true);
    calling(false);
    if (connected) esp_a2d_sink_disconnect(peer);
    update_visibility();
    beep_due = true;
    publish_state();
}

static void pairing_over(bool call) {  // invisible again; call: the phones from before are called back
    pairing_until = 0;
    update_visibility();
    if (call) calling(enabled && !connected);
    publish_state();
}

// the audio PLL hits 44.1 and 48 kHz exactly; the default clock gets there with a fractional divider, whose uneven
// edges the PCM5102A's PLL (locked to the bit clock) turns into jitter. (No audible difference on mine, but cleaner.)
static i2s_std_clk_config_t clock_for(uint32_t rate) {
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    clk.clk_src = I2S_CLK_SRC_APLL;
    return clk;
}

static void set_rate(uint32_t rate) {
    playing_rate = rate;
    tone_stale = true;
    i2s_std_clk_config_t clk = clock_for(rate);
    i2s_channel_disable(tx);
    i2s_channel_reconfig_std_clock(tx, &clk);
    i2s_channel_enable(tx);
}

// the phone's volume: 0..127 over 50 dB, so its steps are even in loudness; 0 is silent, 127 untouched
static void set_volume(uint8_t v) {
    volume = v & 127;
    gain = volume == 127 ? 32768 : volume ? (int32_t)(32768 * powf(10, (volume - 127) * 50.f / 127 / 20)) : 0;
}

static uint8_t next_tl(void) {  // AVRCP's transaction label, 0..15
    static uint8_t tl;
    return tl++ & 15;
}

// the phone reports play and pause at once over AVRCP (if it can); a notification is one-shot, so it's renewed
static void avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *p) {
    if (event == ESP_AVRC_CT_CONNECTION_STATE_EVT) {
        avrc_up = p->conn_stat.connected;
        phone_says = -1;
        publish_state();
        if (avrc_up) esp_avrc_ct_send_get_rn_capabilities_cmd(next_tl());
    } else if ((event == ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT &&
                esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &p->get_rn_caps_rsp.evt_set,
                                                   ESP_AVRC_RN_PLAY_STATUS_CHANGE)) ||
               (event == ESP_AVRC_CT_CHANGE_NOTIFY_EVT && p->change_ntf.event_id == ESP_AVRC_RN_PLAY_STATUS_CHANGE)) {
        if (event == ESP_AVRC_CT_CHANGE_NOTIFY_EVT) {
            phone_says = p->change_ntf.event_parameter.playback == ESP_AVRC_PLAYBACK_PLAYING;
            publish_state();
        }
        esp_avrc_ct_send_register_notification_cmd(next_tl(), ESP_AVRC_RN_PLAY_STATUS_CHANGE, 0);
    }
}

static void avrc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *p) {
    if (event == ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT) {
        set_volume(p->set_abs_vol.volume);
    } else if (event == ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT && p->reg_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE) {
        esp_avrc_rn_param_t rn = {.volume = volume};  // (the phone asks once: then it sends its volume itself)
        esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_VOLUME_CHANGE, ESP_AVRC_RN_RSP_INTERIM, &rn);
    }
}

static void press_key(uint8_t key) {  // a key on the phone's remote control (AVRCP)
    esp_avrc_ct_send_passthrough_cmd(next_tl(), key, ESP_AVRC_PT_CMD_STATE_PRESSED);
    esp_avrc_ct_send_passthrough_cmd(next_tl(), key, ESP_AVRC_PT_CMD_STATE_RELEASED);
}

static void play_pause(void) { press_key(is_playing() ? ESP_AVRC_PT_CMD_PAUSE : ESP_AVRC_PT_CMD_PLAY); }

// the newest device wins: one paired before that connects while another plays takes over. The receiver plays one at
// a time and Bluedroid closes the newcomer's audio request without a word, so its link coming up is the sign: the
// playing one is dropped and the newcomer called. The dropped one is refused, and can't take over, for 15 s (no
// ping-pong). (A paired device that opens a link for something else, e.g. a service query, takes over too.)
// Bluetooth's task only.
static esp_bd_addr_t switch_to, dropped;
static TickType_t switch_at, dropped_at;  // (0: no hand-over under way; none dropped)

static bool within(TickType_t since, int ms) {
    return since && xTaskGetTickCount() - since < pdMS_TO_TICKS(ms);
}

static TickType_t now_nonzero(void) {
    TickType_t t = xTaskGetTickCount();
    return t ? t : 1;
}

static bool just_dropped(const uint8_t *a) {
    return within(dropped_at, 15000) && !memcmp(a, dropped, sizeof dropped);
}

// a device not paired before only gets in during pairing mode. Bluedroid accepts a Just Works pairing by itself,
// whenever a device that knows the address asks: so one that links up unpaired outside pairing mode is remembered,
// and its pairing taken back (which also drops its link) as soon as it is made. Bluetooth's task only.
static esp_bd_addr_t stranger;
static bool stranger_about;

static bool is_stranger(const uint8_t *a) {
    return stranger_about && !memcmp(a, stranger, sizeof stranger);
}

static bool bonded(const uint8_t *bda) {
    esp_bd_addr_t list[16];
    int n = sizeof list / sizeof *list;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) return false;
    for (int i = 0; i < n; i++)
        if (!memcmp(list[i], bda, sizeof(esp_bd_addr_t))) return true;
    return false;
}

static void a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *p) {
    if (event == ESP_A2D_CONNECTION_STATE_EVT)
        debug("A2DP " ESP_BD_ADDR_STR ": state %d (0 off, 1 connecting, 2 on, 3 closing), reason %d",
              ESP_BD_ADDR_HEX(p->conn_stat.remote_bda), p->conn_stat.state, p->conn_stat.disc_rsn);
    if (event == ESP_A2D_CONNECTION_STATE_EVT && p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
        bool call = !memcmp(p->conn_stat.remote_bda, calling_to, sizeof peer);  // (a call-back or the hand-over's)
        if (call) memset(calling_to, 0, sizeof calling_to);
        memcpy(peer, p->conn_stat.remote_bda, sizeof peer);
        connected = true;
        // refused: switched off or updating meanwhile; a call under way when pairing mode began; the one just dropped;
        // one that was never paired and came outside pairing mode
        if (!enabled || updating || (pairing_until && call) || just_dropped(peer) || is_stranger(peer)) {
            debug("refused");
            esp_a2d_sink_disconnect(peer);
            if (is_stranger(peer)) esp_bt_gap_remove_bond_device(peer);
            return;
        }
        calling_until = 0;  // (found: no more calls, also after a later disconnect)
        if (!memcmp(peer, switch_to, sizeof peer)) switch_at = 0;  // (handed over)
        pairing_over(false);  // (done)
        esp_bd_addr_t last[2] = {0};
        size_t n = last_phones(last);
        if (!n || memcmp(last[0], peer, sizeof peer)) {  // (not the most recent already: now it is, that one second)
            memcpy(last[1], last[0], sizeof peer);
            memcpy(last[0], peer, sizeof peer);
            nvs_set_blob(store, "last", last, (n ? 2 : 1) * sizeof peer);
            nvs_commit(store);
        }
        esp_bt_gap_read_remote_name(peer);  // (its name comes in the GAP callback)
    } else if (event == ESP_A2D_CONNECTION_STATE_EVT && p->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
        // (any call to it that was under way is over; a hand-over to it failed)
        if (!memcmp(p->conn_stat.remote_bda, calling_to, sizeof peer)) memset(calling_to, 0, sizeof calling_to);
        if (!memcmp(p->conn_stat.remote_bda, switch_to, sizeof peer)) switch_at = 0;
        if (!connected || memcmp(peer, p->conn_stat.remote_bda, sizeof peer)) return;  // (not the one playing)
        connected = false;
        audio[0] = 0;
        playing = false;  // an active stream can disconnect without a suspend event
        phone_says = -1;  // (its remote control closes a moment later: "playing" would be told once more)
        phone[0] = 0;
        stale = true;     // (before the volume changes: see i2s_task)
        set_volume(127);  // (the next phone starts at full: one without volume control keeps it)
        update_visibility();
        if (enabled && p->conn_stat.disc_rsn == ESP_A2D_DISC_RSN_ABNORMAL) {  // (lost, not let go: look for it)
            call_in_10s();
        }
        // dropped for a newcomer: now call it (not if switched off, into pairing mode or updating meanwhile)
        if (within(switch_at, 15000) && enabled && !pairing_until && !updating) {
            if (connect_to(switch_to) != ESP_OK) switch_at = 0;
        }
        publish_state();
    } else if (event == ESP_A2D_AUDIO_STATE_EVT) {
        bool was = playing;
        playing = p->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED;
        if (playing) prefetching = true;
        if (playing != was) publish_state();
    } else if (event == ESP_A2D_AUDIO_CFG_EVT && p->audio_cfg.mcc.type == ESP_A2D_MCT_SBC) {
        const esp_a2d_cie_sbc_t *sbc = &p->audio_cfg.mcc.cie.sbc_info;
        mono_pcm = sbc->ch_mode == ESP_A2D_SBC_CIE_CH_MODE_MONO;
        uint8_t sf = sbc->samp_freq;
        uint32_t rate = sf & ESP_A2D_SBC_CIE_SF_48K ? 48000 : sf & ESP_A2D_SBC_CIE_SF_32K ? 32000 : 44100;
        set_rate(rate);
        // what the sender chose, for judging the sound (Home Assistant's Audio sensor): the highest bit rate its
        // bitpool allows. 328 kbit/s is the usual best, PipeWire's SBC-XQ about 450 to 550.
        bool joint = sbc->ch_mode == ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO;
        bool dual = sbc->ch_mode == ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL;
        unsigned blocks = sbc->block_len == ESP_A2D_SBC_CIE_BLOCK_LEN_16 ? 16 : sbc->block_len == ESP_A2D_SBC_CIE_BLOCK_LEN_12 ? 12 :
                          sbc->block_len == ESP_A2D_SBC_CIE_BLOCK_LEN_8 ? 8 : 4;
        unsigned subbands = sbc->num_subbands == ESP_A2D_SBC_CIE_NUM_SUBBANDS_8 ? 8 : 4;
        snprintf(audio, sizeof audio, "%s kHz %s, %u kbit/s", rate == 48000 ? "48" : rate == 32000 ? "32" : "44.1",
                 joint ? "joint stereo" : dual ? "dual channel" : mono_pcm ? "mono" : "stereo",
                 sbc_kbps(rate, mono_pcm ? 1 : 2, joint, blocks, subbands, sbc->max_bitpool, dual));
        publish_state();
    }
}

static void queue_pcm(const int16_t *samples, size_t count) {
    if (!xRingbufferSend(ring, samples, count * sizeof *samples, 0)) lost++;  // drop audio when the buffer is full
}

static void a2d_data(const uint8_t *data, uint32_t len) {
    TickType_t now = xTaskGetTickCount(), wait = now - heard;
    if (wait > widest && wait < pdMS_TO_TICKS(1000)) widest = wait;  // (longer: a pause, not a late packet)
    heard = now;
    send_pcm((const int16_t *)data, len / sizeof(int16_t), mono_pcm, queue_pcm);
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p) {
    if (event == ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT) {  // (HCI reason + 0x100: 0x108 lost, 0x113 the phone, 0x116 here)
        debug("link down: reason 0x%x", p->acl_disconn_cmpl_stat.reason);
        if (is_stranger(p->acl_disconn_cmpl_stat.bda)) stranger_about = false;
    }
    if (event == ESP_BT_GAP_AUTH_CMPL_EVT && is_stranger(p->auth_cmpl.bda)) {  // (paired itself in, uninvited)
        debug("refused: not paired before, and not in pairing mode");
        esp_bt_gap_remove_bond_device(p->auth_cmpl.bda);
    }
    if (event == ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT && p->acl_conn_cmpl_stat.stat == ESP_BT_STATUS_SUCCESS) {
        uint8_t *a = p->acl_conn_cmpl_stat.bda;  // (a link from another, paired device, not a call: it takes over)
        if (!pairing_until && !bonded(a)) {
            memcpy(stranger, a, sizeof stranger);
            stranger_about = true;
        } else if (is_stranger(a)) {
            stranger_about = false;  // (back in pairing mode: now it may)
        }
        if (enabled && connected && !updating && !within(switch_at, 15000) && memcmp(a, peer, sizeof peer) &&
            memcmp(a, calling_to, sizeof calling_to) && !just_dropped(a) && bonded(a) &&
            esp_a2d_sink_disconnect(peer) == ESP_OK) {
            debug("switching to " ESP_BD_ADDR_STR, ESP_BD_ADDR_HEX(a));
            memcpy(switch_to, a, sizeof switch_to);
            memcpy(dropped, peer, sizeof dropped);
            switch_at = dropped_at = now_nonzero();
        }
    } else if (event == ESP_BT_GAP_CFM_REQ_EVT) {  // (pairing asked of the receiver: only in pairing mode. Just Works
                                                    // Bluedroid accepts by itself; the receiver is invisible then)
        esp_bt_gap_ssp_confirm_reply(p->cfm_req.bda, pairing_until);
    } else if (event == ESP_BT_GAP_PIN_REQ_EVT) {  // (old phones: pin 0000)
        esp_bt_pin_code_t pin = {'0', '0', '0', '0'};
        esp_bt_gap_pin_reply(p->pin_req.bda, pairing_until, 4, pin);
    } else if (event == ESP_BT_GAP_READ_REMOTE_NAME_EVT && p->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS &&
               connected && !memcmp(peer, p->read_rmt_name.bda, sizeof peer)) {
        strlcpy(phone, (const char *)p->read_rmt_name.rmt_name, sizeof phone);
        publish_state();
    }
}

static void bt_start(void) {
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_BLE));
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    esp_bluedroid_config_t bcfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bluedroid_init_with_cfg(&bcfg));
    ESP_ERROR_CHECK(esp_bluedroid_enable());
    esp_bt_gap_register_callback(gap_cb);
    esp_bt_gap_set_device_name(NAME);
    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof iocap);
    esp_bt_pin_code_t pin = {0};
    esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_VARIABLE, 0, pin);
    ESP_ERROR_CHECK(esp_avrc_ct_init());  // (remote control before A2DP, so it is offered when a phone connects)
    esp_avrc_ct_register_callback(avrc_ct_cb);
    ESP_ERROR_CHECK(esp_avrc_tg_init());
    esp_avrc_tg_register_callback(avrc_tg_cb);
    esp_avrc_rn_evt_cap_mask_t events = {0};
    esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &events, ESP_AVRC_RN_VOLUME_CHANGE);
    esp_avrc_tg_set_rn_evt_cap(&events);
    esp_a2d_register_callback(a2d_cb);
    esp_a2d_sink_register_data_callback(a2d_data);
    ESP_ERROR_CHECK(esp_a2d_sink_init());
    uint8_t on = 1, lift = TREBLE_DEFAULT;  // (the first time: on)
    nvs_get_u8(store, "on", &on);
    nvs_get_u8(store, "treble", &lift);
    treble = lift;
    set_enabled(on);
    if (on && !esp_bt_gap_get_bond_device_num()) pairing();  // (no phone paired yet: pairing mode at once)
}

// ---- audio out: the ring buffer to the DAC, after a prefetch of START (again after it ran dry)

static void i2s_task(void *arg) {
    static int32_t wide[512];  // (the DAC gets 32-bit words: the volume is applied without losing any of the 16 bits)
    for (;;) {
        // (the volume first, then the look at stale: Bluetooth sets them the other way round, so nothing a gone
        // phone still sent is ever played at the volume after it)
        int32_t level = gain;
        if (stale) {
            stale = false;
            size_t n;
            for (void *d; (d = xRingbufferReceiveUpTo(ring, &n, 0, RING));) vRingbufferReturnItem(ring, d);
            prefetching = true;
        }
        if (prefetching) {
            UBaseType_t waiting;
            vRingbufferGetInfo(ring, NULL, NULL, NULL, NULL, &waiting);
            if (waiting < START) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            prefetching = false;
        }
        size_t n, written;
        UBaseType_t fill;
        vRingbufferGetInfo(ring, NULL, NULL, NULL, NULL, &fill);
        if (fill < least) least = fill;
        if (fill > most) most = fill;
        uint8_t *d = xRingbufferReceiveUpTo(ring, &n, pdMS_TO_TICKS(50), sizeof wide / 2);
        if (!d) {  // ran dry (paused, or the phone fell behind): the DAC gets silence until it is refilled
            if (is_playing()) gaps++;  // (a pause can count as one: the stream's end is reported late)
            prefetching = true;
            continue;
        }
        // (the ring holds whole 16-bit stereo frames: every chunk starts on a sample)
        static bool lifting;
        bool lift = treble;  // (one look a block: switched on in between, it would run without its fresh start)
        if (lift && (!lifting || tone_stale)) {  // (switched on, or a new rate: no click from old samples)
            tone_stale = false;
            treble_at(&tone, TREBLE_HZ, playing_rate);
        }
        lifting = lift;
        if (lifting) treble_pcm((const int16_t *)d, wide, n / 2, level, &tone);
        else scale_pcm((const int16_t *)d, wide, n / 2, level);
        vRingbufferReturnItem(ring, d);
        i2s_channel_write(tx, wide, n * 2, &written, portMAX_DELAY);
    }
}

// the driver had nothing new to send: the DAC gets one of its buffers (240 frames) of silence
static bool i2s_starved(i2s_chan_handle_t handle, i2s_event_data_t *event, void *arg) {
    if (!prefetching && is_playing()) silent++;
    return false;
}

static void i2s_start(void) {
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.auto_clear = true;  // (silence when no audio comes)
    ESP_ERROR_CHECK(i2s_new_channel(&chan, &tx, NULL));
    i2s_std_config_t std = {
        .clk_cfg = clock_for(44100),  // (set_rate follows the phone)
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = PIN_BCK, .ws = PIN_LCK, .dout = PIN_DIN, .din = I2S_GPIO_UNUSED},
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &std));
    i2s_event_callbacks_t events = {.on_send_q_ovf = i2s_starved};
    ESP_ERROR_CHECK(i2s_channel_register_event_callback(tx, &events, NULL));
    ESP_ERROR_CHECK(i2s_channel_enable(tx));
}

// ---- updates: ../flash.sh pushes the image to http://<host>/update with UPDATE_PASSWORD; /version is the running build

#ifndef UPDATE_PASSWORD
#define UPDATE_PASSWORD MQTT_PASSWORD  // (secrets.h may leave it out: the MQTT password then)
#endif

// flash.sh identifies each image by the first nine hexadecimal digits of its ELF hash.
static void format_version(const esp_app_desc_t *app, char version[10]) {
    const uint8_t *sha = app->app_elf_sha256;
    snprintf(version, 10, "%02x%02x%02x%02x%x", sha[0], sha[1], sha[2], sha[3], sha[4] >> 4);
}

static esp_err_t version_get(httpd_req_t *r) {  // the build, " trial" until this new version has reached MQTT
    char v[sizeof "123456789 trial"];
    format_version(esp_app_get_description(), v);
    if (on_trial && !confirmed) strcat(v, " trial");
    return httpd_resp_sendstr(r, v);
}

static esp_err_t update_post(httpd_req_t *r) {
    char auth[sizeof("Bearer " UPDATE_PASSWORD)];
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!UPDATE_PASSWORD[0] || httpd_req_get_hdr_value_len(r, "Authorization") != sizeof auth - 1 ||
        httpd_req_get_hdr_value_str(r, "Authorization", auth, sizeof auth) != ESP_OK ||
        strcmp(auth, "Bearer " UPDATE_PASSWORD)) {
        httpd_resp_set_status(r, "401 Unauthorized");
        return httpd_resp_sendstr(r, "wrong password\n");
    }
    if (updating || !part || !r->content_len || r->content_len > part->size) {
        httpd_resp_set_status(r, "400 Bad Request");
        return httpd_resp_sendstr(r, updating ? "an update is running\n" : "no image, or too big\n");
    }
    if (on_trial && !confirmed) {  // (ESP-IDF takes no update before the running one is confirmed)
        httpd_resp_set_status(r, "409 Conflict");
        return httpd_resp_sendstr(r, "the running build is still on trial: try again in two minutes\n");
    }
    updating = true;  // (the phone dropped meanwhile: no air time for both)
    bool dropped = connected;
    if (dropped) esp_a2d_sink_disconnect(peer);
    update_visibility();
    esp_ota_handle_t ota;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    bool begun = err == ESP_OK;
    static char buf[1024];
    for (size_t left = r->content_len, stalls = 0; err == ESP_OK && left;) {
        int n = httpd_req_recv(r, buf, left < sizeof buf ? left : sizeof buf);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 6) continue;  // (5 s each: given up after 30 s without data)
        if (n <= 0) {
            err = ESP_ERR_TIMEOUT;
        } else {
            stalls = 0;
            left -= n;
            err = esp_ota_write(ota, buf, n);
        }
    }
    if (begun && err != ESP_OK) esp_ota_abort(ota);
    else if (begun) err = esp_ota_end(ota);  // (checks the image)
    if (err == ESP_OK) {
        nvs_erase_key(store, "failed");  // (a new trial: if it fails, that is told again, also for a version that
        nvs_commit(store);               // failed before)
        err = esp_ota_set_boot_partition(part);
    }
    if (err != ESP_OK) httpd_resp_set_status(r, "500 Internal Server Error");
    httpd_resp_sendstr(r, err == ESP_OK ? "done: restarting\n" : esp_err_to_name(err));
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));  // (the answer out first)
        esp_restart();
    }
    updating = false;
    update_visibility();
    if (enabled && dropped) call_in_10s();  // (it failed: the phone it dropped is called back)
    return ESP_OK;
}

static void update_server_start(void) {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 1;  // (one client: flash.sh)
    cfg.lru_purge_enable = true;
    httpd_handle_t server;
    if (httpd_start(&server, &cfg) != ESP_OK) return;  // (no updates over Wi-Fi then; USB still works)
    httpd_uri_t version = {.uri = "/version", .method = HTTP_GET, .handler = version_get};
    httpd_uri_t update = {.uri = "/update", .method = HTTP_POST, .handler = update_post};
    httpd_register_uri_handler(server, &version);
    httpd_register_uri_handler(server, &update);
}

// ---- MQTT and Home Assistant

static void discovery(const char *kind, const char *object, const char *fields) {
    char topic[64], msg[512];
    snprintf(topic, sizeof topic, "homeassistant/%s/btrx/%s/config", kind, object);
    snprintf(msg, sizeof msg,
             "{%s,\"availability_topic\":\"btrx/availability\",\"device\":{\"identifiers\":[\"btrx\"],"
             "\"name\":\"Bluetooth\",\"model\":\"ESP32 + PCM5102\"}}", fields);
    pub(topic, msg, true);
}

static bool topic_is(esp_mqtt_event_handle_t e, const char *topic) {
    return e->topic_len == (int)strlen(topic) && !memcmp(e->topic, topic, e->topic_len);
}

static void mqtt_cb(void *arg, esp_event_base_t base, int32_t id, void *data) {
    esp_mqtt_event_handle_t e = data;
    if (id == MQTT_EVENT_CONNECTED) {
        mqtt_up = true;
        discovery("switch", "bluetooth",
                  "\"name\":null,\"unique_id\":\"btrx_bluetooth\",\"icon\":\"mdi:bluetooth-audio\","
                  "\"command_topic\":\"btrx/bluetooth/set\",\"state_topic\":\"btrx/bluetooth\"");
        discovery("sensor", "phone",
                  "\"name\":\"Phone\",\"unique_id\":\"btrx_phone\",\"icon\":\"mdi:cellphone-sound\","
                  "\"state_topic\":\"btrx/phone\"");
        discovery("sensor", "audio",
                  "\"name\":\"Audio\",\"unique_id\":\"btrx_audio\",\"icon\":\"mdi:waveform\","
                  "\"state_topic\":\"btrx/audio\"");
        discovery("switch", "playing",
                  "\"name\":\"Playing\",\"unique_id\":\"btrx_playing\",\"icon\":\"mdi:play-pause\","
                  "\"command_topic\":\"btrx/playing/set\",\"state_topic\":\"btrx/playing\"");
        discovery("switch", "pairing",
                  "\"name\":\"Pairing\",\"unique_id\":\"btrx_pairing\",\"icon\":\"mdi:bluetooth-connect\","
                  "\"command_topic\":\"btrx/pairing/set\",\"state_topic\":\"btrx/pairing\"");
        discovery("switch", "treble",
                  "\"name\":\"Treble correction\",\"unique_id\":\"btrx_treble\",\"icon\":\"mdi:equalizer\","
                  "\"entity_category\":\"config\",\"command_topic\":\"btrx/treble/set\","
                  "\"state_topic\":\"btrx/treble\"");
        discovery("sensor", "firmware",
                  "\"name\":\"Firmware\",\"unique_id\":\"btrx_firmware\",\"icon\":\"mdi:chip\","
                  "\"entity_category\":\"diagnostic\",\"state_topic\":\"btrx/version\"");
        discovery("sensor", "status",
                  "\"name\":\"Status\",\"unique_id\":\"btrx_status\",\"icon\":\"mdi:heart-pulse\","
                  "\"entity_category\":\"diagnostic\",\"state_topic\":\"btrx/status\","
                  "\"json_attributes_topic\":\"btrx/status/attributes\"");
        pub("btrx/availability", "online", true);
        esp_netif_ip_info_t ip;
        char addr[16];
        esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip);
        snprintf(addr, sizeof addr, IPSTR, IP2STR(&ip.ip));
        pub("btrx/ip", addr, true);
        pub("btrx/status", status, true);
        pub("btrx/status/attributes", status_details, true);
        char version[10];
        format_version(esp_app_get_description(), version);
        pub("btrx/version", version, true);
        esp_mqtt_client_subscribe(mqtt, "btrx/bluetooth/set", 1);
        esp_mqtt_client_subscribe(mqtt, "btrx/playing/set", 1);
        esp_mqtt_client_subscribe(mqtt, "btrx/treble/set", 1);
        esp_mqtt_client_subscribe(mqtt, "btrx/pairing/set", 1);
        publish_state();
        if (on_trial && !confirmed) confirmed = esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        mqtt_up = false;
    } else if (id == MQTT_EVENT_DATA && e->current_data_offset == 0 && e->data_len == e->total_data_len) {
        // (a command in one piece: a switch to ON or OFF. Anything else, or nothing to do: Home Assistant gets the
        // real state back)
        int on = e->data_len == 2 && !memcmp(e->data, "ON", 2) ? 1
                 : e->data_len == 3 && !memcmp(e->data, "OFF", 3) ? 0 : -1;
        if (topic_is(e, "btrx/bluetooth/set")) {
            if (on >= 0 && on != enabled) set_enabled(on);
            else publish_state();
        } else if (topic_is(e, "btrx/playing/set") && !e->retain) {
            if (on >= 0 && on != is_playing() && avrc_up) press_key(on ? ESP_AVRC_PT_CMD_PLAY : ESP_AVRC_PT_CMD_PAUSE);
            else publish_state();  // (also with no phone to tell)
        } else if (topic_is(e, "btrx/treble/set")) {
            if (on >= 0 && on != treble) keep("treble", treble = on);
            publish_state();
        } else if (topic_is(e, "btrx/pairing/set") && !e->retain) {  // (as the button held; off: never mind)
            if (on == 1 && !pairing_until && !updating) pairing();
            else if (on == 0 && pairing_until) pairing_over(true);
            else publish_state();
        }
    }
}

// ---- Wi-Fi

static void wifi_cb(void *arg, esp_event_base_t base, int32_t id, void *data) {
    static bool mqtt_started;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect();  // (and again after every drop)
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && !mqtt_started) {
        esp_wifi_set_max_tx_power(80);  // (on Wi-Fi: full 20 dBm again, the start-up peaks are over)
        // (MQTT reconnects by itself from now on; if it couldn't start, once more at the next address)
        mqtt_started = !mqtt || esp_mqtt_client_start(mqtt) == ESP_OK;
        if (!mqtt && !MQTT_BROKER[0] && on_trial && !confirmed)
            confirmed = esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
    }
}

static void wifi_start(void) {
    if (!WIFI_SSID[0]) return;  // (on its own: Bluetooth only, and its memory and air time all for the audio)
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, HOST);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_cb, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_cb, NULL);
    esp_mqtt_client_config_t mcfg = {
        .broker.address.uri = MQTT_BROKER,
        .credentials = {.username = MQTT_USER, .client_id = HOST, .authentication.password = MQTT_PASSWORD},
        .session = {.keepalive = 15,
                    .last_will = {.topic = "btrx/availability", .msg = "offline", .qos = 1, .retain = 1}},
    };
    if (MQTT_BROKER[0]) {
        mqtt = esp_mqtt_client_init(&mcfg);
        if (mqtt) esp_mqtt_client_register_event(mqtt, ESP_EVENT_ANY_ID, mqtt_cb, NULL);
        else ESP_LOGE(TAG, "MQTT client initialization failed");
    }
    wifi_config_t wcfg = {.sta = {.ssid = WIFI_SSID, .password = WIFI_PASSWORD, .listen_interval = 3}};
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MAX_MODEM);  // (Wi-Fi sleeps between beacons: more air time for Bluetooth)
    esp_wifi_set_max_tx_power(60);       // 15 dBm until it's on Wi-Fi: smaller start-up peaks for a weak charger
}

// ---- the button, hangs and the memory report

// two short rising notes through the DAC for pairing mode; quiet (-24 dBFS)
static void beep(void) {
    static int16_t buf[512];  // (256 stereo frames, 1 KB at a time into the ring)
    const int frames = 44100 * 90 / 1000;  // (90 ms each; at 48 kHz a little higher and shorter)
    for (int k = 0; k < 2; k++) {
        float step = 2 * (float)M_PI * (k ? 880 : 660) / 44100, phase = 0;
        for (int i = 0; i < frames;) {
            int n = 0;
            for (; n < 256 && i < frames; n++, i++, phase += step) {
                float fade = fminf(1, fminf(i, frames - i) / 220.f);  // (5 ms in and out: no clicks)
                buf[2 * n] = buf[2 * n + 1] = (int16_t)(2000 * fade * sinf(phase));
            }
            xRingbufferSend(ring, buf, n * 4, pdMS_TO_TICKS(200));
        }
    }
}

static void house_task(void *arg) {
    gpio_config_t io = {.pin_bit_mask = 1ULL << PIN_BUTTON, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&io);
    bool down = false, held = false;
    TickType_t changed = 0, reported = 0, online = 0;
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        if (mqtt_up) online = now;
        // ponytail: this task also reads the button, so a press waits while MQTT is stuck on a dead network; its own
        // task if that ever matters
        static char note[160];
        while (xQueueReceive(notes, note, 0)) pub("btrx/debug", note, false);
        if (state_changed) {
            state_changed = false;
            send_state();
        }
        // off MQTT for 5 minutes, after it was on, and no audio playing: something hung (Wi-Fi, Bluetooth or both);
        // restart. (Not without MQTT at all: nothing to tell.) (A time another task sets is read before the clock:
        // set since this round began, it would be ahead of `now`, and 49 days ago by the subtraction.)
        TickType_t last = heard, called = called_at;
        if (online && now - online > pdMS_TO_TICKS(300000) && xTaskGetTickCount() - last > pdMS_TO_TICKS(300000) &&
            !updating) {
            silent_restart = SILENT;
            esp_restart();
        }
        if ((gpio_get_level(PIN_BUTTON) == 0) != down && now - changed > pdMS_TO_TICKS(50)) {  // (bounce ignored)
            changed = now;
            down = !down;
            if (!down && !held && avrc_up) play_pause();  // pressed briefly (on release): play/pause
            held = false;
        }
        if (down && !held && now - changed > pdMS_TO_TICKS(3000)) {  // held 3 s: pairing mode
            held = true;
            pairing();
        }
        if (pairing_until && (int32_t)(pairing_until - now) <= 0) pairing_over(false);  // its 2 minutes over
        if (calling_until && (int32_t)(calling_until - now) <= 0) calling_until = 0;  // (over: not a deadline again
                                                                                       // when the ticks wrap)
        if (enabled && !connected && !updating && calling_until &&
            xTaskGetTickCount() - called > pdMS_TO_TICKS(10000)) call_back();
        if (beep_due && !connected && !stale) {  // (after what the dropped phone still sent, not in the middle of it)
            beep_due = false;
            beep();
        }
        // a new version not on MQTT within 2 minutes: restart, the bootloader goes back to the one before
        if (on_trial && !confirmed && now > pdMS_TO_TICKS(120000)) esp_restart();
        if (now - reported > pdMS_TO_TICKS(30000)) {
            reported = now;
            char msg[96];
            snprintf(msg, sizeof msg, "free %u, largest %u, lowest %u", (unsigned)esp_get_free_heap_size(),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                     (unsigned)esp_get_minimum_free_heap_size());
            pub("btrx/heap", msg, false);
            if (playing) {
                snprintf(msg, sizeof msg, "lost %u, ran dry %u, silent %u, fill %u-%u of %u, longest wait %u ms",
                         (unsigned)lost, (unsigned)gaps, (unsigned)silent, (unsigned)least, (unsigned)most, RING,
                         (unsigned)pdTICKS_TO_MS(widest));
                pub("btrx/buffer", msg, false);
            }
            lost = gaps = silent = most = widest = 0;
            least = RING;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void read_last_start(void) {
    esp_reset_reason_t r = esp_reset_reason();
    bool silent = r == ESP_RST_SW && silent_restart == SILENT;
    silent_restart = 0;
    bool crashed = silent || r == ESP_RST_PANIC || r == ESP_RST_BROWNOUT || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
                   r == ESP_RST_WDT;
    const char *why = silent ? "restart (no MQTT for 5 min)" : r == ESP_RST_POWERON ? "power on"
                      : r == ESP_RST_SW ? "restart (update)"
                      : r == ESP_RST_PANIC ? "crash" : r == ESP_RST_BROWNOUT ? "brownout"
                      : crashed ? "watchdog" : "other";
    if (crashed) status = "crashed";
    char crash[320] = "";  // (the summary of the core dump ESP-IDF writes to flash on a crash)
    esp_core_dump_summary_t *sum = malloc(sizeof *sum);
    if (sum && esp_core_dump_image_check() == ESP_OK && esp_core_dump_get_summary(sum) == ESP_OK) {
        int n = snprintf(crash, sizeof crash, "task %s, pc 0x%lx, backtrace", sum->exc_task, (unsigned long)sum->exc_pc);
        for (uint32_t i = 0; i < sum->exc_bt_info.depth && n < (int)sizeof crash - 12; i++)
            n += snprintf(crash + n, sizeof crash - n, " 0x%lx", (unsigned long)sum->exc_bt_info.bt[i]);
        esp_core_dump_image_erase();
    }
    free(sum);
    esp_ota_img_states_t state;
    on_trial = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
               state == ESP_OTA_IMG_PENDING_VERIFY;
    // a new version that didn't come up stays on record until an update replaces it, but the status is "rolled back"
    // only on the start that followed: which failure was told already is kept, and forgotten when an update installs
    // a new version
    char failed[10] = "", told[10] = "";
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t desc;
    if (bad && esp_ota_get_partition_description(bad, &desc) == ESP_OK) format_version(&desc, failed);
    size_t len = sizeof told;
    nvs_get_str(store, "failed", told, &len);
    if (store && !on_trial && failed[0] && strcmp(failed, told)) {
        status = "rolled back";
        nvs_set_str(store, "failed", failed);
        nvs_commit(store);
    }
    snprintf(status_details, sizeof status_details, "{\"start\":\"%s\",\"crash\":\"%s\",\"failed_version\":\"%s\"}",
             why, crash, failed);
}

void app_main(void) {
    esp_reset_reason_t reset = esp_reset_reason();
    if (reset == ESP_RST_POWERON || reset == ESP_RST_BROWNOUT)  // (just plugged in, or the supply sagged: let the
        vTaskDelay(pdMS_TO_TICKS(1500));                        // charger settle before the radios' start-up peaks)
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {  // (erased: the pairings and the
        nvs_flash_erase();                                                          // last phone are lost, but it
        nvs = nvs_flash_init();                                                     // starts; else it never got on
    }                                                                               // Wi-Fi, USB only)
    ESP_ERROR_CHECK(nvs);
    if (nvs_open("btrx", NVS_READWRITE, &store) != ESP_OK) store = 0;  // (it plays all the same; nothing is kept)
    read_last_start();
    ring = xRingbufferCreate(RING, RINGBUF_TYPE_BYTEBUF);  // (first, while the memory is still in one piece)
    notes = xQueueCreate(6, 160);
    if (!ring || !notes) esp_restart();
    i2s_start();
    if (xTaskCreatePinnedToCore(i2s_task, "i2s", 3072, NULL, configMAX_PRIORITIES - 3, NULL, 1) != pdPASS) esp_restart();
    bt_start();
    if (WIFI_SSID[0]) vTaskDelay(pdMS_TO_TICKS(2000));  // (the two radios' start-up peaks one after the other: started
    wifi_start();                                      // together they browned out a sagging charger)
    if (WIFI_SSID[0]) update_server_start();
    if (xTaskCreate(house_task, "house", 3072, NULL, 2, NULL) != pdPASS) esp_restart();
    ESP_LOGW(TAG, "started: %s %s", status, status_details);
}
