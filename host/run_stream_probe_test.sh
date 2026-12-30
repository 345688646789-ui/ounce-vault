#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cc -O2 -Wall -Wextra -I"$ROOT/include" \
   "$HERE/test_stream_probe.c" "$ROOT/source/ov_stream_probe.c" \
   -o "$HERE/test_stream_probe"
"$HERE/test_stream_probe"
rm -f "$HERE/test_stream_probe"
