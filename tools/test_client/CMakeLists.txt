# lanrd-test-client (PLAN.md 9.3). Added from host/CMakeLists.txt after lanrd_host_core, whose
# socket helpers and host clock it reuses. Options and loss simulation are a library so the
# host test binary can unit-test them.

add_library(lanrd_test_client_lib STATIC
    credentials.cpp
    drop_sim.cpp
    options.cpp
    session.cpp)
target_include_directories(lanrd_test_client_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lanrd_test_client_lib PUBLIC lanrd_host_core lanrd_common ws2_32)

add_executable(lanrd-test-client main.cpp)
target_link_libraries(lanrd-test-client PRIVATE lanrd_test_client_lib winmm)
