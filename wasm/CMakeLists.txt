# The WebAssembly boundary.
#
# ### One core, two builds
#
#                         core/src  (qpe_core)
#                        /                    \
#                       /                      \
#              native build                  wasm build
#          qpe_wasm_api (static lib)        qpe.wasm / qpe.js
#          linked into the test suite       loaded by TypeScript
#
# `qpe_api.cpp` is compiled by both. There is no second implementation, no
# `engine_wasm.cpp`, and no `#ifdef __EMSCRIPTEN__` in the boundary source. The native
# target exists precisely so the C ABI can be tested by the ordinary C++ test suite:
# a boundary that can only be exercised through a browser is a boundary that does not
# get tested.

# --------------------------------------------------------------- native target --
#
# Always built. `tests/unit/wasm_api_test.cpp` links this and calls
# qpe_analyze_query() directly, so the contract is covered on every `ctest` run
# whether or not a wasm toolchain is installed.
add_library(qpe_wasm_api STATIC qpe_api.cpp)
target_link_libraries(qpe_wasm_api PUBLIC qpe_core)
target_include_directories(qpe_wasm_api PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# ----------------------------------------------------------------- wasm target --
#
# Building the actual .wasm needs a cross-compiler, so it is a separate invocation of
# CMake with a toolchain file rather than a target in this build. `scripts/build-wasm.sh`
# drives it. Two toolchains are supported:
#
#   Emscripten (emcc)   The right choice for the browser. Produces qpe.wasm plus a
#                       JavaScript loader that handles instantiation, memory growth
#                       and the file-system shims, and works in every browser without
#                       further glue.
#
#   wasi-sdk (clang)    A standalone wasm32-wasi module. No JavaScript loader, so the
#                       host supplies the WASI imports — Node has them built in, and a
#                       browser needs a small shim. Useful where Emscripten cannot be
#                       installed, and it proves the boundary is not Emscripten-specific.
#
# `QPE_WASM_TOOLCHAIN` records which produced the module, so the TypeScript loader
# knows whether to expect a JS glue file or to instantiate the module itself.

if(QPE_WASM_BUILD)
  message(STATUS "qpe: configuring the WebAssembly module (${QPE_WASM_TOOLCHAIN})")

  add_executable(qpe_wasm qpe_api.cpp)
  target_link_libraries(qpe_wasm PRIVATE qpe_core)
  target_include_directories(qpe_wasm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

  # The exported surface. Kept explicit rather than exporting everything: a smaller
  # export table is a smaller module, and it documents the boundary in the build.
  set(QPE_EXPORTS
      qpe_analyze_query
      qpe_check_policy
      qpe_free
      qpe_engine_version
      qpe_contract_version)

  if(QPE_WASM_TOOLCHAIN STREQUAL "emscripten")
    string(JOIN "\",\"_" QPE_EMS_EXPORTS ${QPE_EXPORTS})
    set(QPE_EMS_EXPORTS "[\"_${QPE_EMS_EXPORTS}\"]")
    set_target_properties(qpe_wasm PROPERTIES
      OUTPUT_NAME "qpe"
      SUFFIX ".js"
      LINK_FLAGS "\
-sMODULARIZE=1 \
-sEXPORT_NAME=createQpeModule \
-sEXPORTED_FUNCTIONS=${QPE_EMS_EXPORTS} \
-sEXPORTED_RUNTIME_METHODS=['ccall','cwrap','UTF8ToString','stringToNewUTF8'] \
-sALLOW_MEMORY_GROWTH=1 \
-sINITIAL_MEMORY=33554432 \
-sSTACK_SIZE=5242880 \
-sENVIRONMENT=web,worker,node \
-sFILESYSTEM=0 \
-sDISABLE_EXCEPTION_CATCHING=0 \
-O2")
    # MODULARIZE + EXPORT_NAME gives a factory function instead of a global, so several
    # instances can coexist and nothing is added to `window`.
    # ALLOW_MEMORY_GROWTH because a large plan's JSON can exceed the initial heap.
    # FILESYSTEM=0 removes the emulated file system: the module reads no files, and
    # including it would add tens of kilobytes for nothing.
    # STACK_SIZE is raised because the parser and plan walkers are recursive.

  elseif(QPE_WASM_TOOLCHAIN STREQUAL "wasi")
    # A standalone reactor module: it exports its functions and has no `main` to run.
    # `--no-entry` is what makes it a library rather than a command.
    set(QPE_WASI_EXPORTS "")
    foreach(sym ${QPE_EXPORTS})
      string(APPEND QPE_WASI_EXPORTS " -Wl,--export=${sym}")
    endforeach()
    # -fno-exceptions is applied to the WHOLE wasi build in the root CMakeLists, not
    # just this target: the standard library's own internal throws in qpe_core need it
    # too. See the comment there.
    set_target_properties(qpe_wasm PROPERTIES
      OUTPUT_NAME "qpe"
      SUFFIX ".wasm"
      LINK_FLAGS "-Wl,--no-entry -Wl,--export=malloc -Wl,--export=free${QPE_WASI_EXPORTS} \
-Wl,--initial-memory=33554432 -Wl,-z,stack-size=5242880 -O2")
    # malloc and free are exported too: without a JavaScript loader the host has to
    # allocate the argument buffer inside the module's linear memory itself.
  else()
    message(FATAL_ERROR "QPE_WASM_TOOLCHAIN must be 'emscripten' or 'wasi'")
  endif()
endif()
