# lanrd_common: protocol code shared by the host and the tools (PLAN.md section 4).
# Added from host/CMakeLists.txt with add_subdirectory (DECISIONS.md D-008); it uses the
# lanrd_build_settings target defined there.

find_package(OpenSSL 3 REQUIRED)

add_library(lanrd_common STATIC
    src/crypto.cpp
    src/frame_assembler.cpp
    src/nack_tracker.cpp
    src/pair_client.cpp
    src/pairing_uri.cpp
    src/replay_window.cpp
    src/wire.cpp)
target_include_directories(lanrd_common PUBLIC include)
target_link_libraries(lanrd_common
    PUBLIC lanrd_build_settings
    PRIVATE OpenSSL::Crypto)
