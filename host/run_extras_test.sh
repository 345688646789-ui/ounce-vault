#!/bin/sh
# Host tests for the offline Per-Game Extras Finder.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d /tmp/ov_extras_XXXXXX)
trap 'rm -rf "$tmp"' EXIT
cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -std=gnu11 \
  -Iinclude source/ov_extras.c host/extras_test.c -o "$tmp/extras_test"
OV_EXTRAS_TMP="$tmp/tree" "$tmp/extras_test"
