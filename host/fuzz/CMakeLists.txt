# libFuzzer targets (PLAN.md 9.4), built only by the windows-fuzz preset. Run them with
# tools/run_fuzzers.ps1.
#
# libFuzzer only sees coverage from code compiled with /fsanitize=fuzzer, so the protocol sources
# are compiled again here into lanrd_common_fuzz. The normal lanrd_common, which the gtest
# executables link, stays without it: /fsanitize=fuzzer also links libFuzzer's main().

find_package(OpenSSL 3 REQUIRED)

set(LANRD_COMMON_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../common)

add_library(lanrd_common_fuzz STATIC
    ${LANRD_COMMON_SRC}/src/crypto.cpp
    ${LANRD_COMMON_SRC}/src/frame_assembler.cpp
    ${LANRD_COMMON_SRC}/src/nack_tracker.cpp
    ${LANRD_COMMON_SRC}/src/pairing_uri.cpp
    ${LANRD_COMMON_SRC}/src/replay_window.cpp
    ${LANRD_COMMON_SRC}/src/wire.cpp)
target_include_directories(lanrd_common_fuzz PUBLIC ${LANRD_COMMON_SRC}/include)
target_compile_options(lanrd_common_fuzz PRIVATE /fsanitize=fuzzer)
target_link_libraries(lanrd_common_fuzz
    PUBLIC lanrd_build_settings
    PRIVATE OpenSSL::Crypto)

function(lanrd_add_fuzzer name)
    add_executable(${name} ${name}.cpp)
    target_compile_options(${name} PRIVATE /fsanitize=fuzzer)
    target_link_libraries(${name} PRIVATE lanrd_common_fuzz)
endfunction()

lanrd_add_fuzzer(fuzz_control)
lanrd_add_fuzzer(fuzz_udp)
lanrd_add_fuzzer(fuzz_pairing_uri)

# fuzz_rtp: the host's depacketizer and H.264/SDP helpers, compiled here with /fsanitize=fuzzer.
add_executable(fuzz_rtp
    fuzz_rtp.cpp
    ../src/h264_util.cpp
    ../src/rtp_depacketizer.cpp
    ../src/sdp_parse.cpp)
target_include_directories(fuzz_rtp PRIVATE ../src)
target_compile_options(fuzz_rtp PRIVATE /fsanitize=fuzzer)
target_link_libraries(fuzz_rtp PRIVATE lanrd_common_fuzz)
