# The benchmark harness.
#
# A separate binary rather than a test, because its output is a report rather than a
# pass/fail — and because a benchmark that ran on every `ctest` would make the test
# suite slow for no gain. It does exit non-zero when a query fails to plan, so CI can
# still use it as a smoke check.
add_executable(qpe-bench benchmark.cpp)
target_link_libraries(qpe-bench PRIVATE qpe_core)
