#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cc -O2 -Wall -Wextra -I"$ROOT/include" \
   "$HERE/arcade_test.c" "$ROOT/source/ov_arcade.c" \
   -lm -o "$HERE/arcade_test"
"$HERE/arcade_test"
rm -f "$HERE/arcade_test"
