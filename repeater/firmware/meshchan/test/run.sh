#!/usr/bin/env bash
# Compila y corre las pruebas del núcleo meshchan en el PC.
# Baja ArduinoJson (la MISMA versión que usa el fork observer) a test/.deps.
set -euo pipefail
cd "$(dirname "$0")/.."

AJ_VER=7.4.3
DEPS=test/.deps
mkdir -p "$DEPS" build
if [ ! -f "$DEPS/ArduinoJson.h" ]; then
  curl -sSfL -o "$DEPS/ArduinoJson.h" \
    "https://github.com/bblanchon/ArduinoJson/releases/download/v$AJ_VER/ArduinoJson-v$AJ_VER.h"
fi

${CXX:-g++} -std=c++17 -O1 -g -Wall -Wextra -Werror -Wno-maybe-uninitialized -fsanitize=address,undefined \
  -isystem "$DEPS" src/MeshchanCore.cpp test/test_core.cpp -o build/test_core
./build/test_core test/vectores.json
