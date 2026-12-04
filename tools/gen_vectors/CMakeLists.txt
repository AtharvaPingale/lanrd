# gen_vectors: writes protocol/test-vectors (PLAN.md 9.2). Added from host/CMakeLists.txt.

add_executable(lanrd_gen_vectors main.cpp)
set_target_properties(lanrd_gen_vectors PROPERTIES OUTPUT_NAME gen_vectors)
target_link_libraries(lanrd_gen_vectors PRIVATE lanrd_common nlohmann_json::nlohmann_json)

# Fails if the committed vectors no longer match what the C++ code produces (PLAN.md rule 5).
add_test(NAME gen_vectors.up_to_date
    COMMAND lanrd_gen_vectors check ${CMAKE_CURRENT_SOURCE_DIR}/../../protocol/test-vectors)
