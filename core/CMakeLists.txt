# The engine. Architecture Decision 16: depends on the C++ standard library and
# nothing else. No GoogleTest, no JSON library, no Boost.
add_library(qpe_core STATIC
    src/common/diagnostic.cpp
    src/sql/token.cpp
    src/sql/lexer.cpp
    src/sql/parser.cpp
    src/ast/ast.cpp
    src/ast/expression.cpp
    src/ast/ast_printer.cpp
    src/catalog/types.cpp
    src/catalog/schema.cpp
    src/binder/bound_expression.cpp
    src/binder/scope.cpp
    src/binder/binder.cpp
    src/algebra/operators.cpp
    src/algebra/relational_expr.cpp
    src/plan/plan_node.cpp
    src/plan/planner.cpp
    src/plan/plan_printer.cpp
    src/plan/plan_validator.cpp
    src/opt/predicate_utils.cpp
    src/opt/optimization_event.cpp
    src/opt/join_pushdown_policy.cpp
    src/opt/required_columns.cpp
    src/opt/join_graph.cpp
    src/opt/join_graph_extractor.cpp
    src/opt/join_enumerator.cpp
    src/stats/statistics.cpp
    src/stats/statistics_json.cpp
    src/cost/cost_estimator.cpp
    src/cost/selectivity.cpp
    src/cost/cardinality_estimator.cpp
    src/cost/cost_model.cpp
    src/cost/statistics_cost_estimator.cpp
    src/opt/rules/predicate_pushdown.cpp
    src/opt/rules/projection_pruning.cpp
    src/opt/rules/join_reordering.cpp
    src/opt/optimizer.cpp
    src/physical/physical_node.cpp
    src/physical/physical_planner.cpp
    src/json/json_writer.cpp
    src/json/json_parser.cpp
    src/json/serialize_ast.cpp
    src/json/serialize_plan.cpp
    src/json/serialize_optimizer.cpp
    src/json/serialize_physical.cpp
    src/json/serialize_postgres.cpp
    src/db/database.cpp
    src/db/sql_policy.cpp
    src/db/fake_adapter.cpp
    src/db/postgres_plan.cpp
    src/db/postgres_adapter.cpp
    src/db/postgres_statistics.cpp
    src/db/postgres_catalog.cpp
    src/compare/plan_comparison.cpp
    src/api/analyze.cpp
)
target_include_directories(qpe_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

# ---------------------------------------------------------------- PostgreSQL --
#
# libpq is OPTIONAL. Without it the engine still builds and every test that does
# not need a live server still runs; `postgres_adapter.cpp` compiles to a stub that
# reports why. Making PostgreSQL a hard dependency would mean nobody could work on
# the parser without installing a database.
#
# Only postgres_adapter.cpp and postgres_statistics.cpp ever see libpq's headers.
find_package(PostgreSQL QUIET)
if(PostgreSQL_FOUND)
  target_compile_definitions(qpe_core PUBLIC QPE_WITH_POSTGRES)
  target_include_directories(qpe_core PRIVATE ${PostgreSQL_INCLUDE_DIRS})
  target_link_libraries(qpe_core PUBLIC ${PostgreSQL_LIBRARIES})
  message(STATUS "qpe: PostgreSQL support ENABLED (${PostgreSQL_INCLUDE_DIRS})")
else()
  message(STATUS "qpe: PostgreSQL support DISABLED (libpq not found); "
                 "the engine builds and the adapter reports it is unavailable")
endif()
