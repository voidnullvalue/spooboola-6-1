#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
cc -std=c11 -Wall -Wextra -Werror -O2 -I ../components/light_protocol -o test-protocol test-protocol.c ../components/light_protocol/protocol.c
./test-protocol
rm -f test-protocol
