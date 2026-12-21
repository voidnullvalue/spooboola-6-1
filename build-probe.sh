#!/usr/bin/env bash
set -eo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
source "${PARTY_LIGHT_IDF:-../party-light-swd-idf}/export.sh"
cmake --preset board_esp32c3_super_mini
cmake --build build/build_esp32c3_super_mini --parallel "${PARTY_LIGHT_JOBS:-4}"
