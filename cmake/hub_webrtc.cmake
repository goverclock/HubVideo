set(NO_MEDIA ON CACHE BOOL "Build only WebRTC data channels" FORCE)
set(NO_WEBSOCKET ON CACHE BOOL "Hub uses HTTPS for signaling" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "Skip libdatachannel examples" FORCE)
set(NO_TESTS ON CACHE BOOL "Skip libdatachannel standalone tests" FORCE)

if (PLATFORM_SWITCH)
    set(USE_MBEDTLS ON CACHE BOOL "Use the Switch TLS libraries" FORCE)
    include("${CMAKE_CURRENT_LIST_DIR}/hub_switch_dtls.cmake")
endif ()

set(hub_webrtc_license_dir "${CMAKE_BINARY_DIR}/resources/hub/licenses")
set(hub_webrtc_license_commands
    COMMAND ${CMAKE_COMMAND} -E make_directory "${hub_webrtc_license_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HUB_WEBRTC_SOURCE_DIR}/LICENSE" "${hub_webrtc_license_dir}/libdatachannel.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HUB_WEBRTC_SOURCE_DIR}/deps/libjuice/LICENSE" "${hub_webrtc_license_dir}/libjuice.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HUB_WEBRTC_SOURCE_DIR}/deps/usrsctp/LICENSE.md" "${hub_webrtc_license_dir}/usrsctp.md"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HUB_WEBRTC_SOURCE_DIR}/deps/plog/LICENSE" "${hub_webrtc_license_dir}/plog.txt")

add_subdirectory("${HUB_WEBRTC_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/hub-webrtc" EXCLUDE_FROM_ALL)

if (PLATFORM_SWITCH)
    list(APPEND hub_webrtc_license_commands
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HUB_MBEDTLS_SOURCE_DIR}/LICENSE" "${hub_webrtc_license_dir}/mbedtls.txt")
    foreach (hub_target datachannel-static juice-static usrsctp)
        target_compile_definitions(${hub_target} PRIVATE __SWITCH__ _DEFAULT_SOURCE)
        target_compile_options(${hub_target} PRIVATE -mtp=soft -ftls-model=local-exec)
    endforeach ()
    # libnx uses a length byte before the address family in sockaddr.
    target_compile_definitions(usrsctp PUBLIC HAVE_SCONN_LEN)
    target_include_directories(usrsctp PRIVATE "${CMAKE_CURRENT_LIST_DIR}/switch-webrtc-compat")
endif ()
