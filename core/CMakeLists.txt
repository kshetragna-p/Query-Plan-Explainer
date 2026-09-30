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
    src/cost/cost_estimator.cpp
    src/opt/rules/predicate_pushdown.cpp
    src/opt/rules/projection_pruning.cpp
    src/opt/rules/join_reordering.cpp
    src/opt/optimizer.cpp
    src/json/json_writer.cpp
    src/json/serialize_ast.cpp
    src/json/serialize_plan.cpp
    src/json/serialize_optimizer.cpp
)
target_include_directories(qpe_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
