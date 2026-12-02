idf_component_register(SRCS "main.c" INCLUDE_DIRS ".")

# Adding or removing the optional settings must also rebuild an existing checkout.
file(GLOB network_settings CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/secrets.h")
if(network_settings)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HAVE_NETWORK_SETTINGS)
endif()
