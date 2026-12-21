#!/bin/bash
# Local build only. Never flashes a board.
set -euo pipefail
cd "$(dirname "$0")/.."
deps="${NATIVE_DEPS:-$PWD/.local}"
if [[ -z "${NATIVE_DEPS:-}" && ! -d .local/src ]]; then
    if [[ -d ../.local/src ]]; then deps="$(cd ../.local && pwd)"
    elif [[ -d ../gbr3-link-mini/.local/src ]]; then deps="$(cd ../gbr3-link-mini/.local && pwd)"; fi
fi
export NATIVE_DEPS="$deps"
export IDF_PATH="$deps/src/esp-idf" IDF_TOOLS_PATH="$deps/idf-tools"
export IDF_PYTHON_ENV_PATH="$IDF_TOOLS_PATH/python_env/idf6.1_py3.12_env"
export IDF_COMPONENT_MANAGER=0 PYTHONDONTWRITEBYTECODE=1
T="$IDF_TOOLS_PATH/tools"
export ESP_ROM_ELF_DIR="$T/esp-rom-elfs/20241011"
export PATH="$IDF_PYTHON_ENV_PATH/bin:$T/cmake/4.0.3/CMake.app/Contents/bin:$T/ninja/1.12.1:$T/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin:$T/esp32ulp-elf/2.38_20240113/esp32ulp-elf/bin:$IDF_PATH/tools:$PATH"
python3 tools/prepare.py
python "$IDF_PATH/tools/idf.py" -C "$PWD/.local/generated/firmware" -B "$PWD/build" \
    -DIDF_TARGET=esp32s3 -DSDKCONFIG="$PWD/build/sdkconfig" build
