#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d /tmp/ov_keyscan_XXXXXX)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/sd" "$tmp/user"
cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -std=gnu11 -DOV_KEYSCAN_HOST_TEST \
  -Iinclude source/ov_keyscan.c host/keyscan_test.c -lpthread -o "$tmp/keyscan_test"
OV_KEYSCAN_SD="$tmp/sd" OV_KEYSCAN_USER="$tmp/user" "$tmp/keyscan_test"
