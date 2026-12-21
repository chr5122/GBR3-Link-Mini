#!/bin/bash
# Only for a new macOS arm64 checkout. Local tools and source dependencies only.
set -euo pipefail
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="$PWD/.local/idf-tools" IDF_PATH="$PWD/.local/src/esp-idf"
export PIP_CACHE_DIR="$PWD/.local/pip-cache" PYTHONDONTWRITEBYTECODE=1
mkdir -p .local/src
if [ ! -e .local/src/gb-link ]; then
    git init -q .local/src/gb-link
    git -C .local/src/gb-link fetch --depth 1 https://github.com/GB-Link/GB-Link-Switch-LDN.git 03a54d191e9a3f390ba65ebc83d2d833fd661608
    git -C .local/src/gb-link checkout --detach FETCH_HEAD
fi
if [ ! -e "$IDF_PATH" ]; then
    git clone --branch v6.1 --depth 1 --shallow-submodules --recursive --jobs 6 https://github.com/espressif/esp-idf.git "$IDF_PATH"
fi
python3.12 tools/prepare.py
python3.12 "$IDF_PATH/tools/idf_tools.py" install --targets=esp32s3 xtensa-esp-elf esp32ulp-elf esp-rom-elfs cmake ninja
python3.12 "$IDF_PATH/tools/idf_tools.py" install-python-env --features=core
