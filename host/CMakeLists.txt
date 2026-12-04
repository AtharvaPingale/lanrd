cmake_minimum_required(VERSION 3.25)

project(lanrd VERSION 0.1.0 LANGUAGES CXX)

if(NOT MSVC)
    message(FATAL_ERROR "lanrd-host builds only with MSVC (PLAN.md section 3).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT, matching the x64-windows-static vcpkg triplet (DECISIONS.md D-007).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(LANRD_WARNINGS_AS_ERRORS "Compile with /WX (Release and CI presets)" OFF)
set(LANRD_SANITIZE "" CACHE STRING "Sanitizer to enable: empty or 'address'")
option(LANRD_FUZZ "Build libFuzzer targets (windows-fuzz preset)" OFF)

if(LANRD_SANITIZE STREQUAL "address" OR LANRD_FUZZ)
    # ASan must instrument every lanrd object file, not only the fuzz targets.
    add_compile_options(/fsanitize=address)
    add_link_options(/INCREMENTAL:NO)
elseif(NOT LANRD_SANITIZE STREQUAL "")
    message(FATAL_ERROR "Unsupported LANRD_SANITIZE value '${LANRD_SANITIZE}'")
endif()

# Compiler settings shared by every lanrd target (PLAN.md section 8).
add_library(lanrd_build_settings INTERFACE)
target_compile_options(lanrd_build_settings INTERFACE
    /W4 /permissive- /utf-8 /Zc:__cplusplus
    $<$<BOOL:${LANRD_WARNINGS_AS_ERRORS}>:/WX>)
target_compile_definitions(lanrd_build_settings INTERFACE
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00
    LANRD_VERSION="${PROJECT_VERSION}")

find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(unofficial-nayuki-qr-code-generator CONFIG REQUIRED)

# --- Shared protocol library (common/) and tools ---
enable_testing()
add_subdirectory(../common ${CMAKE_CURRENT_BINARY_DIR}/common)
add_subdirectory(../tools/gen_vectors ${CMAKE_CURRENT_BINARY_DIR}/tools/gen_vectors)

# --- Host core library: everything except main(), so tests can link it ---
add_library(lanrd_host_core STATIC
    src/accept_server.cpp
    src/cli.cpp
    src/cmdline_quote.cpp
    src/config.cpp
    src/connection.cpp
    src/device_directory.cpp
    src/device_store.cpp
    src/discovery.cpp
    src/dxgi_outputs.cpp
    src/encoder_process.cpp
    src/encoder_profiles.cpp
    src/h264_util.cpp
    src/input_injector.cpp
    src/input_rx.cpp
    src/host_clock.cpp
    src/logging.cpp
    src/net.cpp
    src/pair_server.cpp
    src/pairing.cpp
    src/power.cpp
    src/probe_command.cpp
    src/rate_limiter.cpp
    src/retransmit_ring.cpp
    src/rtp_depacketizer.cpp
    src/rtp_rx.cpp
    src/run_command.cpp
    src/sdp_parse.cpp
    src/session_manager.cpp
    src/sim_loss.cpp
    src/stream_controller.cpp
    src/system_watcher.cpp
    src/transport.cpp
    src/utf.cpp
    src/video_sender.cpp
    src/win_util.cpp)
target_include_directories(lanrd_host_core PUBLIC src)
target_link_libraries(lanrd_host_core
    PUBLIC lanrd_build_settings lanrd_common nlohmann_json::nlohmann_json spdlog::spdlog
    PRIVATE crypt32 dnsapi dxgi iphlpapi user32 ws2_32 wtsapi32
        unofficial::nayuki-qr-code-generator::nayuki-qr-code-generator)

# --- Test client (PLAN.md 9.3): reuses the host core's socket helpers ---
add_subdirectory(../tools/test_client ${CMAKE_CURRENT_BINARY_DIR}/tools/test_client)

# --- Host executable ---
add_executable(lanrd-host
    src/main.cpp
    lanrd-host.manifest)
target_link_libraries(lanrd-host PRIVATE lanrd_host_core)

# --- Tests ---
enable_testing()
find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(lanrd_host_tests
    tests/accept_server_test.cpp
    tests/bytes_test.cpp
    tests/cli_test.cpp
    tests/cmdline_quote_test.cpp
    tests/config_test.cpp
    tests/connection_test.cpp
    tests/crypto_test.cpp
    tests/device_store_test.cpp
    tests/discovery_test.cpp
    tests/dxgi_outputs_test.cpp
    tests/encoder_process_test.cpp
    tests/encoder_profiles_test.cpp
    tests/frame_assembler_test.cpp
    tests/h264_sdp_test.cpp
    tests/input_injector_test.cpp
    tests/input_release_test.cpp
    tests/input_rx_test.cpp
    tests/net_test.cpp
    tests/pair_server_test.cpp
    tests/pairing_test.cpp
    tests/pairing_uri_test.cpp
    tests/power_test.cpp
    tests/probe_command_test.cpp
    tests/replay_window_test.cpp
    tests/retransmit_ring_test.cpp
    tests/rtp_depacketizer_test.cpp
    tests/rtp_rx_test.cpp
    tests/run_command_test.cpp
    tests/stream_controller_test.cpp
    tests/system_watcher_test.cpp
    tests/test_client_test.cpp
    tests/video_sender_test.cpp
    tests/wire_test.cpp)
# shell32: CommandLineToArgvW, used only to cross-check the quoting.
target_link_libraries(lanrd_host_tests PRIVATE lanrd_host_core lanrd_test_client_lib GTest::gtest_main shell32 ws2_32
    crypt32 dnsapi iphlpapi unofficial::nayuki-qr-code-generator::nayuki-qr-code-generator)
gtest_discover_tests(lanrd_host_tests DISCOVERY_MODE PRE_TEST)

add_test(NAME lanrd_host.version COMMAND lanrd-host --version)
set_tests_properties(lanrd_host.version PROPERTIES
    PASS_REGULAR_EXPRESSION "^lanrd-host ${PROJECT_VERSION}\n$")

# --- Fuzzers (windows-fuzz preset only; PLAN.md 9.4) ---
if(LANRD_FUZZ)
    add_subdirectory(fuzz)
endif()

# pair end to end in a scratch data directory (PLAN.md 6.1.1).
add_test(NAME lanrd_host.pair
    COMMAND ${CMAKE_COMMAND}
        -DEXE=$<TARGET_FILE:lanrd-host>
        -DDIR=${CMAKE_CURRENT_BINARY_DIR}/pair-test-data
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_pair.cmake)

# Loopback end-to-end tests (PLAN.md 9.3) with real FFmpeg: labeled e2e, excluded from the
# normal test presets and from CI. Run with `ctest --preset windows-release-e2e`.
foreach(scenario clean random-loss burst-loss whole-frame-loss baseline restart replacement
        abrupt-reconnect input)
    add_test(NAME e2e.${scenario}
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/../tools/run_e2e.ps1 -Scenario ${scenario}
            -HostExe $<TARGET_FILE:lanrd-host> -ClientExe $<TARGET_FILE:lanrd-test-client>)
    set_tests_properties(e2e.${scenario} PROPERTIES LABELS e2e RUN_SERIAL TRUE TIMEOUT 600)
endforeach()

# tools/firewall.ps1 (P2.11): the dry run needs no elevation; defaults when there's no config.
add_test(NAME tools.firewall_dry_run
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/../tools/firewall.ps1 -DryRun
        -DataDir ${CMAKE_CURRENT_BINARY_DIR}/firewall-no-config)
set_tests_properties(tools.firewall_dry_run PROPERTIES
    PASS_REGULAR_EXPRESSION "TCP 9002 [|] profile Private.*UDP 9001 [|] profile Private")

add_test(NAME lanrd_host.manifest
    COMMAND ${CMAKE_COMMAND}
        -DMT=${CMAKE_MT}
        -DEXE=$<TARGET_FILE:lanrd-host>
        -DOUT=${CMAKE_CURRENT_BINARY_DIR}/lanrd-host.extracted.manifest
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_manifest.cmake)
