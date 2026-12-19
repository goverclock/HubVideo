set(HUB_MBEDTLS_SOURCE_DIR "" CACHE PATH "Path to the official Mbed TLS 2.28.10 sources")
set(hub_tls_root "${DEVKITPRO}/portlibs/switch")
set(hub_tls_src "${HUB_MBEDTLS_SOURCE_DIR}/library")
if (NOT EXISTS "${hub_tls_src}/ssl_tls.c")
    message(FATAL_ERROR "Switch WebRTC requires -DHUB_MBEDTLS_SOURCE_DIR pointing to Mbed TLS 2.28.10")
endif ()
foreach (hub_headers IN ITEMS "${HUB_MBEDTLS_SOURCE_DIR}/include" "${hub_tls_root}/include")
    file(STRINGS "${hub_headers}/mbedtls/version.h" hub_mbedtls_version
        REGEX "^#define MBEDTLS_VERSION_STRING +\"2\\.28\\.10\"$")
    if (NOT hub_mbedtls_version)
        message(FATAL_ERROR "Switch WebRTC requires matching Mbed TLS 2.28.10 sources and SDK headers")
    endif ()
endforeach ()

# The desktop Hub peer requires DTLS use_srtp negotiation even for a data channel.
# Isolate the SRTP-enabled SSL structs and symbols from curl/mpv's SDK TLS library.
if (CMAKE_HOST_WIN32)
    set(hub_nm_options --plugin=NUL)
endif ()
execute_process(
    COMMAND "${CMAKE_NM}" ${hub_nm_options} --extern-only --defined-only "${hub_tls_root}/lib/libmbedtls.a"
    OUTPUT_VARIABLE hub_tls_symbols
    COMMAND_ERROR_IS_FATAL ANY)
string(REGEX MATCHALL "mbedtls_[A-Za-z0-9_]+" hub_tls_symbols "${hub_tls_symbols}")
list(APPEND hub_tls_symbols mbedtls_ssl_conf_srtp_mki_value_supported mbedtls_ssl_dtls_srtp_set_mki_value
    mbedtls_ssl_conf_dtls_srtp_protection_profiles mbedtls_ssl_get_dtls_srtp_negotiation_result)
list(REMOVE_DUPLICATES hub_tls_symbols)
set(hub_tls_config "#pragma once\n#define MBEDTLS_SSL_DTLS_SRTP\n")
foreach (hub_symbol IN LISTS hub_tls_symbols)
    string(APPEND hub_tls_config "#define ${hub_symbol} hub_dtls_${hub_symbol}\n")
endforeach ()
set(hub_tls_config_file "${CMAKE_CURRENT_BINARY_DIR}/hub-dtls-config.h")
file(CONFIGURE OUTPUT "${hub_tls_config_file}" CONTENT "${hub_tls_config}" @ONLY)

add_library(hub_switch_dtls STATIC
    "${hub_tls_src}/debug.c"
    "${hub_tls_src}/ssl_cache.c"
    "${hub_tls_src}/ssl_ciphersuites.c"
    "${hub_tls_src}/ssl_cli.c"
    "${hub_tls_src}/ssl_cookie.c"
    "${hub_tls_src}/ssl_msg.c"
    "${hub_tls_src}/ssl_srv.c"
    "${hub_tls_src}/ssl_ticket.c"
    "${hub_tls_src}/ssl_tls.c"
    "${hub_tls_src}/ssl_tls13_keys.c")
target_include_directories(hub_switch_dtls PUBLIC "${hub_tls_root}/include")
target_compile_definitions(hub_switch_dtls PUBLIC "MBEDTLS_USER_CONFIG_FILE=\"${hub_tls_config_file}\"")
target_link_libraries(hub_switch_dtls PUBLIC
    "${hub_tls_root}/lib/libmbedx509.a" "${hub_tls_root}/lib/libmbedcrypto.a")
add_library(MbedTLS::MbedTLS INTERFACE IMPORTED GLOBAL)
target_link_libraries(MbedTLS::MbedTLS INTERFACE hub_switch_dtls)
