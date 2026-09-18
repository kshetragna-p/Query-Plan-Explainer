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
)
target_link_libraries(qpe_tests PRIVATE qpe_core GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(qpe_tests)
