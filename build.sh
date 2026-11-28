#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

EM_SYS_CACHE="$(em-config CACHE 2>/dev/null || true)"
if [ -n "$EM_SYS_CACHE" ] && [ -d "$EM_SYS_CACHE" ] && [ ! -w "$EM_SYS_CACHE" ]; then
  export EM_CACHE="/private/tmp/em_cache"
  if [ ! -d "$EM_CACHE/sysroot" ]; then
    mkdir -p "$EM_CACHE"
    cp -R "$EM_SYS_CACHE"/* "$EM_CACHE/"
  fi
fi

mkdir -p web/wasm

em++ -O3 -std=c++17 \
  src/bg_engine.cpp src/wasm_bridge.cpp \
  -o web/wasm/bg_engine.mjs \
  -s MODULARIZE=1 \
  -s EXPORT_ES6=1 \
  -s EXPORT_NAME=createBgEngine \
  -s ALLOW_MEMORY_GROWTH=0 \
  -s INITIAL_MEMORY=4194304 \
  -s ENVIRONMENT=web,worker,node \
  -s EXPORTED_RUNTIME_METHODS='[]'

ls -lh web/wasm/bg_engine.mjs web/wasm/bg_engine.wasm
