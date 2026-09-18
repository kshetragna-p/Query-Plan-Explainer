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
    src/json/json_writer.cpp
    src/json/serialize_ast.cpp
)
target_include_directories(qpe_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
