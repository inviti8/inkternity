#!/usr/bin/env bash
# Builds the WebAssembly simulation module (rigs + particles) for the web reader.
#   output: build/web-runtime-spike/ink-runtime.js + ink-runtime.wasm
# Needs the Emscripten SDK; set EMSDK to its folder (default D:/Tools/emsdk).
set -euo pipefail

EMSDK="${EMSDK:-/d/Tools/emsdk}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HERE="$ROOT/tools/web-runtime-spike"
OUT="$ROOT/build/web-runtime-spike"
OBJ="$OUT/obj"
JOBS="${JOBS:-2}"
mkdir -p "$OBJ"

export EM_CONFIG="$EMSDK/.emscripten"
PY="$(ls -d "$EMSDK"/python/*/python.exe 2>/dev/null | head -1 || true)"
if [ -n "$PY" ]; then export EMSDK_PYTHON="$PY"; fi
EMCC="$EMSDK/upstream/emscripten/emcc"
[ -f "$EMCC.exe" ] && EMCC="$EMCC.exe"
[ -f "$EMCC.bat" ] && [ ! -f "$EMSDK/upstream/emscripten/emcc.exe" ] && EMCC="$EMCC.bat"

INC=(
  -I"$HERE/shim"
  -I"$ROOT/deps/dragonbones/DragonBones/src"
  -I"$ROOT/deps/dragonbones/3rdParty"
  -I"$ROOT/deps/timelinefx_legacy/source"
  -I"$ROOT/deps/timelinefx_legacy/pugixml"
  -I"$ROOT/deps/miniz"
  -I"$ROOT/src/Skeletal"
  -I"$ROOT/src/CanvasComponents/Particles"
)
DEFS=(-DHVYM_HAS_TIMELINEFX_LEGACY -DHVYM_HAS_DRAGONBONES)
CXXFLAGS=(-O2 -std=c++17 -include cstdlib -Wno-deprecated -Wno-unused-value "${DEFS[@]}" "${INC[@]}")

SRCS=()
while IFS= read -r f; do SRCS+=("$f"); done < <(find "$ROOT/deps/dragonbones/DragonBones/src" -name '*.cpp' | sort)
for f in "$ROOT"/deps/timelinefx_legacy/source/*.cpp; do SRCS+=("$f"); done
SRCS+=("$ROOT/deps/timelinefx_legacy/pugixml/pugixml.cpp"
       "$ROOT/src/Skeletal/SkiaDragonBones.cpp"
       "$ROOT/src/CanvasComponents/Particles/LegacyFxLibrary.cpp"
       "$ROOT/src/CanvasComponents/Particles/LegacyFxRenderer.cpp"
       "$HERE/runtime.cpp")

compile_one() {
  local src="$1" obj
  obj="$OBJ/$(echo "${src#$ROOT/}" | tr '/\\' '__').o"
  if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ "$HERE/shim/skia_shim.h" -nt "$obj" ]; then
    echo "  cc ${src#$ROOT/}"
    "$EMCC" "${CXXFLAGS[@]}" -c "$src" -o "$obj"
  fi
}

running=0
for s in "${SRCS[@]}"; do
  compile_one "$s" &
  running=$((running + 1))
  if [ "$running" -ge "$JOBS" ]; then wait -n; running=$((running - 1)); fi
done
wait

if [ ! -f "$OBJ/miniz.o" ] || [ "$ROOT/deps/miniz/miniz.c" -nt "$OBJ/miniz.o" ]; then
  echo "  cc deps/miniz/miniz.c"
  "$EMCC" -O2 -I"$ROOT/deps/miniz" -c "$ROOT/deps/miniz/miniz.c" -o "$OBJ/miniz.o"
fi

echo "  link ink-runtime"
EMXX="${EMCC/emcc/em++}"
"$EMXX" -O2 "$OBJ"/*.o -o "$OUT/ink-runtime.js" \
  -sMODULARIZE=1 -sEXPORT_NAME=InkRuntime -sENVIRONMENT=web -sFILESYSTEM=0 \
  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 \
  -sEXPORTED_FUNCTIONS=_malloc,_free \
  -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAPF32,HEAPU32,HEAP32,UTF8ToString,stringToUTF8,lengthBytesUTF8

ls -l "$OUT/ink-runtime.js" "$OUT/ink-runtime.wasm"
