cmake_minimum_required(VERSION 3.16)
project(query_plan_explainer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QPE_BUILD_TESTS "Build unit tests" ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

# -Werror=switch is deliberate: our AST uses enum tags instead of std::variant,
# and this flag is what recovers variant's exhaustiveness checking. Adding an
# ExprKind without handling it everywhere becomes a compile error.
add_compile_options(-Wall -Wextra -Werror=switch)

add_subdirectory(core)
add_subdirectory(cli)

if(QPE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
