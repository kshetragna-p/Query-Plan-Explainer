cmake_minimum_required(VERSION 3.16)
project(query_plan_explainer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QPE_BUILD_TESTS "Build unit tests" ON)
option(QPE_BUILD_CLI   "Build the command-line tools" ON)
option(QPE_BUILD_BENCH "Build the benchmark harness" ON)
# The WebAssembly module is built by a SEPARATE cmake invocation with a
# cross-compiling toolchain file — see scripts/build-wasm.sh. These options exist so
# that invocation can ask for it; the native build always ignores them and builds the
# boundary as a plain static library instead, so the C ABI is covered by the ordinary
# test suite.
option(QPE_WASM_BUILD "Build the WebAssembly module (needs a wasm toolchain)" OFF)
set(QPE_WASM_TOOLCHAIN "emscripten" CACHE STRING "emscripten | wasi")

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

# -Werror=switch is deliberate: our AST uses enum tags instead of std::variant,
# and this flag is what recovers variant's exhaustiveness checking. Adding an
# ExprKind without handling it everywhere becomes a compile error.
add_compile_options(-Wall -Wextra -Werror=switch)

# ------------------------------------------------------- exceptions and wasm --
#
# The engine contains no `throw` and no `try` (Architecture Decision 3), so nothing in
# our own code needs exception support. The C++ standard library headers still do:
# libc++'s containers call `__throw_length_error` internally on an allocation-size
# overflow, which drags in `__cxa_throw`.
#
# wasi-sdk ships a libc++abi built WITHOUT exception support, so that symbol does not
# exist to link against. Compiling the module with -fno-exceptions makes libc++ turn
# those internal throws into `abort()` instead — the right behaviour for a wasm module,
# where a 4GB allocation failure is not something a caller could recover from anyway.
#
# Applied only to the wasi wasm build. Emscripten's libc++ does support exceptions, and
# the native build keeps them so the test suite can use GoogleTest's assertion
# machinery and the reference evaluator can throw on an unsupported plan node.
if(QPE_WASM_BUILD AND QPE_WASM_TOOLCHAIN STREQUAL "wasi")
  add_compile_options(-fno-exceptions)
  message(STATUS "qpe: building without exceptions (wasi-sdk libc++abi has no "
                 "exception support; the engine needs none)")
endif()

add_subdirectory(core)
add_subdirectory(wasm)

if(QPE_BUILD_CLI)
  add_subdirectory(cli)
endif()

if(QPE_BUILD_BENCH)
  add_subdirectory(bench)
endif()

if(QPE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
