#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .local/tests
clang -std=c11 -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Ifirmware firmware/native_core.c tests/test_core.c -o .local/tests/core
.local/tests/core
clang -std=c11 -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Ifirmware firmware/native_core.c firmware/native_rev_core.c \
  firmware/rfu_reliable.c tests/test_rev_core.c -o .local/tests/rev_core
.local/tests/rev_core
clang -std=c11 -Wall -Wextra -Werror -pedantic -O2 -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Ifirmware firmware/rfu_reliable.c tests/test_reliable_sim.c -o .local/tests/reliable_sim
.local/tests/reliable_sim
clang -std=c11 -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Ifirmware firmware/cable_translator.c tests/ct_harness.c -o .local/tests/ct_harness
node tests/cable_compat.mjs
clang -std=c11 -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Ifirmware firmware/native_core.c firmware/cable_translator.c \
  firmware/native_cable_core.c tests/test_cable_core.c -o .local/tests/cable_core
.local/tests/cable_core
# Regenerate the pinned bridge before testing the same shim that goes on the board.
python3.12 tools/prepare.py
fw=.local/generated/firmware
for test in post_trade upstream; do
    src=tests/post_trade.c
    if [[ "$test" == upstream ]]; then src="$fw/tools/trade_shim_test.c"; fi
    clang -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
      -fno-omit-frame-pointer -I"$fw/common" "$src" "$fw/common/trade_shim.c" -o ".local/tests/$test"
    UBSAN_OPTIONS=halt_on_error=1 ".local/tests/$test" > ".local/tests/$test.log"
    if [[ "$test" == post_trade ]]; then
        grep -F 'PASS v036' .local/tests/post_trade.log
        grep -F 'PASS v037' .local/tests/post_trade.log
        grep -q 'sync ask_parent b=1 pMiss=08000' .local/tests/post_trade.log
        grep -q 'sync restored b=1 idx=15' .local/tests/post_trade.log
        grep -q 'sync wait b=2 pMiss=00001 cMiss=1ffff' .local/tests/post_trade.log
        grep -q 'sync done b=5 n=4' .local/tests/post_trade.log
        grep -q 'sync reanchor b=2' .local/tests/post_trade.log
    fi
    tail -1 ".local/tests/$test.log"
done
clang -std=c11 -Wall -Wextra -Werror -pedantic -O1 -fsanitize=address,undefined \
    -Ifirmware tests/menu_trace.c -o .local/tests/menu_trace
.local/tests/menu_trace
