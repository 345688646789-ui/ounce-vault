#!/bin/sh
# Host tests for delete/move protection in the Files tab and MTP server.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d /tmp/ov_protect_run_XXXXXX)
trap 'rm -rf "$tmp"' EXIT

python3 - "$tmp/protect_fs_delete.inc" <<'PY'
from pathlib import Path
import sys
s = Path("source/ov_fs.c").read_text()
a = s.index("static bool delete_path_unchecked_gate(")
b = s.index("static void count_tree(", a)
Path(sys.argv[1]).write_text(s[a:b])
PY


python3 - "$tmp/protect_mtp_fs.inc" <<'PY'
from pathlib import Path
import sys
s = Path("source/ov_mtp.cpp").read_text()
Path(sys.argv[1]).write_text(s[:s.index("struct MtpStreamJob {")] + "\n} // namespace\n")
PY
flags="-O1 -g -Wall -Wextra -fsanitize=address,undefined"
# shellcheck disable=SC2086
cc $flags -std=gnu11 -DOV_MOVE_HOST -I"$tmp" -Iinclude \
  host/protect_test.c source/ov_protect.c source/ov_move.c source/ov_safety.c -o "$tmp/protect_test"
"$tmp/protect_test"

deps=/workspace/ounce-vault/reference/build-audit/deps
set +u
if [ -n "$DEPS_DIR" ]; then deps=$DEPS_DIR; fi
set -u
inc="-I$tmp -Ihost/protect_stubs -Iinclude -Ivendor -Iseedswap_engine/source -Iseedswap_engine/source/compat -Ithird_party/libhaze/include -I$deps/include"
# shellcheck disable=SC2086
cc $flags -std=gnu11 $inc -c source/ov_protect.c -o "$tmp/protect.o"
# shellcheck disable=SC2086
cc $flags -std=gnu11 $inc -c source/ov_safety.c -o "$tmp/safety.o"
# shellcheck disable=SC2086
cc $flags -std=gnu11 $inc -c vendor/sha256.c -o "$tmp/sha.o"
# shellcheck disable=SC2086
cc $flags -std=gnu11 $inc -c source/ov_keyscan.c -o "$tmp/keyscan.o"
# shellcheck disable=SC2086
cc $flags -std=gnu11 $inc -c source/ov_turbo.c -o "$tmp/turbo.o"
# shellcheck disable=SC2086
c++ $flags -Wno-unused-parameter -Wno-unused-function -std=gnu++20 -ffunction-sections -fdata-sections -Wl,--gc-sections $inc \
  host/protect_mtp_test.cpp "$tmp/protect.o" "$tmp/safety.o" "$tmp/sha.o" "$tmp/keyscan.o" "$tmp/turbo.o" -lpthread -o "$tmp/protect_mtp_test"
"$tmp/protect_mtp_test"
