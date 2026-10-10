# GoogleTest is vendored under third_party/ so the build needs no network.
# Architecture Section 7: gtest is contained in tests/ and never linked into core/.
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/third_party/googletest
                 ${CMAKE_BINARY_DIR}/_googletest EXCLUDE_FROM_ALL)

add_executable(qpe_tests
    unit/lexer_test.cpp
    unit/parser_test.cpp
    unit/precedence_test.cpp
    unit/error_test.cpp
    unit/json_writer_test.cpp
    unit/serialize_test.cpp
    unit/binder_test.cpp
    unit/planner_test.cpp
    unit/serialize_plan_test.cpp
    unit/predicate_utils_test.cpp
    unit/plan_validator_test.cpp
    unit/pushdown_test.cpp
    unit/pruning_test.cpp
    unit/join_graph_test.cpp
    unit/join_enumerator_test.cpp
    unit/join_reordering_test.cpp
    unit/optimizer_test.cpp
    unit/statistics_test.cpp
    unit/selectivity_test.cpp
    unit/cardinality_test.cpp
    unit/cost_model_test.cpp
    unit/physical_planner_test.cpp
    unit/sql_policy_test.cpp
    unit/database_test.cpp
    unit/comparison_test.cpp
    unit/serialize_postgres_test.cpp
    unit/wasm_api_test.cpp
    unit/postgres_live_test.cpp
    unit/pushdown_property_test.cpp
    support/reference_evaluator.cpp
)
target_link_libraries(qpe_tests PRIVATE qpe_core qpe_wasm_api GTest::gtest_main)
target_include_directories(qpe_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

include(GoogleTest)
gtest_discover_tests(qpe_tests)
