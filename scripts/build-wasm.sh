#!/usr/bin/env bash
#
# Build the WebAssembly module from the same C++ core as the native build.
#
#   ./scripts/build-wasm.sh              # auto-detect a toolchain
#   ./scripts/build-wasm.sh emscripten   # force Emscripten
#   ./scripts/build-wasm.sh wasi         # force wasi-sdk
#
# ### Which toolchain
#
# **Emscripten is the right choice for the browser** and the one to use if it is
# available. It emits a JavaScript loader alongside the .wasm that handles
# instantiation, memory growth and string marshalling, and the result works in every
# browser with no further glue.
#
# **wasi-sdk** is the fallback. It produces a standalone `wasm32-wasi` module with no
# JavaScript at all, which Node can instantiate directly (it has WASI built in) and a
# browser can run with a small shim. It is also proof that the boundary is a plain C
# ABI rather than something Emscripten-shaped: the same `qpe_api.cpp` compiles under
# both, and under the native compiler for the test suite.
#
# Output goes to `wasm/dist/`, which `ts/src/engine/` loads.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIST="$REPO_ROOT/wasm/dist"
REQUESTED="${1:-auto}"

detect_emscripten() {
    if command -v emcc > /dev/null 2>&1; then return 0; fi
    for env_script in "$HOME/emsdk/emsdk_env.sh" /opt/emsdk/emsdk_env.sh; do
        if [ -f "$env_script" ]; then
            # shellcheck disable=SC1090
            source "$env_script" > /dev/null 2>&1 || true
            if command -v emcc > /dev/null 2>&1; then return 0; fi
        fi
    done
    return 1
}

find_wasi_sdk() {
    for candidate in "${WASI_SDK_PATH:-}" /opt/wasi-sdk /usr/local/wasi-sdk "$HOME/wasi-sdk"; do
        if [ -n "$candidate" ] && [ -x "$candidate/bin/clang++" ]; then
            echo "$candidate"
            return 0
        fi
    done
    return 1
}

TOOLCHAIN=""
case "$REQUESTED" in
    emscripten)
        detect_emscripten || { echo "error: emcc not found." >&2; exit 1; }
        TOOLCHAIN="emscripten"
        ;;
    wasi)
        WASI_SDK="$(find_wasi_sdk)" || { echo "error: wasi-sdk not found." >&2; exit 1; }
        TOOLCHAIN="wasi"
        ;;
    auto)
        if detect_emscripten; then
            TOOLCHAIN="emscripten"
        elif WASI_SDK="$(find_wasi_sdk)"; then
            TOOLCHAIN="wasi"
        else
            cat >&2 <<'EOF'
error: no WebAssembly toolchain found.

Install ONE of these:

  Emscripten (recommended for the browser):
    git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
    ~/emsdk/emsdk install latest && ~/emsdk/emsdk activate latest
    source ~/emsdk/emsdk_env.sh

  wasi-sdk (no JavaScript glue; works under Node directly):
    curl -sSL -o /tmp/wasi-sdk.tar.gz \
      https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-24/wasi-sdk-24.0-x86_64-linux.tar.gz
    sudo tar xzf /tmp/wasi-sdk.tar.gz -C /opt && sudo mv /opt/wasi-sdk-24.0-x86_64-linux /opt/wasi-sdk

The native build and the whole C++ test suite — including the tests for this exact
C ABI — do not need either. Only the browser module does.
EOF
            exit 1
        fi
        ;;
    *)
        echo "usage: $0 [auto|emscripten|wasi]" >&2
        exit 2
        ;;
esac

BUILD_DIR="$REPO_ROOT/build-wasm-$TOOLCHAIN"
echo "=== Building the WebAssembly module with $TOOLCHAIN ==="

COMMON_ARGS=(
    -S "$REPO_ROOT"
    -B "$BUILD_DIR"
    -DCMAKE_BUILD_TYPE=Release
    -DQPE_WASM_BUILD=ON
    -DQPE_WASM_TOOLCHAIN="$TOOLCHAIN"
    # The test suite needs GoogleTest and a native compiler; neither is wanted here.
    -DQPE_BUILD_TESTS=OFF
    # The CLI links libpq. A wasm module has no sockets, so there is nothing for it to
    # connect to and it must not be built.
    -DQPE_BUILD_CLI=OFF
)

if [ "$TOOLCHAIN" = "emscripten" ]; then
    emcmake cmake "${COMMON_ARGS[@]}" > /dev/null
else
    cmake "${COMMON_ARGS[@]}" \
        -DCMAKE_TOOLCHAIN_FILE="$WASI_SDK/share/cmake/wasi-sdk.cmake" \
        -DWASI_SDK_PREFIX="$WASI_SDK" \
        > /dev/null
fi

cmake --build "$BUILD_DIR" -j"$(nproc 2>/dev/null || echo 4)"

mkdir -p "$DIST"
rm -f "$DIST"/qpe.wasm "$DIST"/qpe.js
found=0
for artifact in "$BUILD_DIR"/wasm/qpe.wasm "$BUILD_DIR"/wasm/qpe.js; do
    if [ -f "$artifact" ]; then
        cp "$artifact" "$DIST/"
        found=1
    fi
done
if [ "$found" -eq 0 ]; then
    echo "error: the build produced no qpe.wasm or qpe.js in $BUILD_DIR/wasm" >&2
    exit 1
fi

# Record which toolchain produced the module, so the TypeScript loader knows whether
# to expect a JavaScript glue file or to instantiate the module itself.
cat > "$DIST/build-info.json" <<EOF
{
  "toolchain": "$TOOLCHAIN",
  "builtAt": "$(date -u +%Y-%m-%dT%H:%M:%SZ)",
  "artifacts": [$(cd "$DIST" && ls qpe.wasm qpe.js 2>/dev/null | sed 's/.*/"&"/' | paste -sd, -)]
}
EOF

echo
echo "=== Output in wasm/dist ==="
ls -lh "$DIST"
echo
echo "Smoke test:  node ts/smoke-test.mjs"
