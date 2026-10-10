#!/usr/bin/env bash
# Copy the built WebAssembly module into the frontend's static directory.
#
# The module is NOT committed and NOT bundled. It is a 3 MB build artifact of the C++
# engine, so it belongs in `wasm/dist/` beside the other build outputs, and the
# frontend fetches it at runtime from `/qpe.wasm`.
#
# Why a script rather than a Vite plugin: `npm run build` must work on a machine with
# no wasm toolchain, using whatever module was built earlier. A plugin that rebuilt the
# engine would make every frontend build depend on clang.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="$here/wasm/dist"
target_dir="$here/web/public"

if [[ ! -f "$source_dir/qpe.wasm" ]]; then
  echo "No WebAssembly module in wasm/dist/." >&2
  echo "Build it first:  ./scripts/build-wasm.sh" >&2
  exit 1
fi

# Is the module older than the engine it was built from?
#
# This is not hypothetical. The module committed at the end of Milestone 7 was built
# eight minutes before the last change to `core/src/catalog/schema.cpp`, so it did not
# know about the `order_items` table — and nothing noticed until a Milestone 8 sample
# query joined through it and the browser reported "Unknown table 'order_items'". The
# C++ test suite could not catch it: it tests the sources, not the artifact.
stale_count=$(find "$here/core/src" "$here/wasm" \
  \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \) \
  -newer "$source_dir/qpe.wasm" 2>/dev/null | wc -l)

if [[ "$stale_count" -gt 0 ]]; then
  echo "WARNING: the WebAssembly module is older than the engine source." >&2
  echo "  $stale_count source file(s) changed after it was built, including:" >&2
  find "$here/core/src" "$here/wasm" \
    \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \) \
    -newer "$source_dir/qpe.wasm" 2>/dev/null | sed 's|^|    |' | head -5 >&2
  echo "  Rebuild it:  ./scripts/build-wasm.sh" >&2
  echo >&2
fi

mkdir -p "$target_dir"
cp "$source_dir/qpe.wasm" "$target_dir/qpe.wasm"
if [[ -f "$source_dir/build-info.json" ]]; then
  cp "$source_dir/build-info.json" "$target_dir/build-info.json"
fi
if [[ -f "$source_dir/qpe.js" ]]; then
  # Emscripten's generated loader, when that toolchain was used.
  cp "$source_dir/qpe.js" "$target_dir/qpe.js"
fi

printf 'Copied %s into web/public/ (%s)\n' \
  "$(basename "$source_dir/qpe.wasm")" \
  "$(du -h "$target_dir/qpe.wasm" | cut -f1)"
