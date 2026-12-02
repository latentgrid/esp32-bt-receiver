# Contributing

Bug reports, ideas and pull requests are welcome.

Run these checks from the repository root. The audio and installer tests run on your computer; the firmware build
needs an active ESP-IDF v5.5.5 environment.

```sh
cc -std=c11 -Wall -Wextra -Werror tests/test_pcm.c -lm -o /tmp/btrx-test-pcm && /tmp/btrx-test-pcm
sh tests/test_flash.sh
(cd firmware && idf.py build)
```
