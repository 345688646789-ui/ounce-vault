#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cc -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -std=gnu11 -I"$ROOT/include" \
   "$HERE/test_turbo.c" "$ROOT/source/ov_turbo.c" "$ROOT/source/ov_protect.c" \
   -o "$HERE/test_turbo"
"$HERE/test_turbo"
rm -f "$HERE/test_turbo"
