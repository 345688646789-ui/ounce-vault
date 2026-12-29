#!/bin/sh
# Build and run the host-side nup_stream test. Output binary goes to /tmp.
set -e
cd "$(dirname "$0")/.."
cc -O1 -g -Wall -Wno-unused-function -Ivendor -Iseedswap_engine/source -Iseedswap_engine/include \
   host/nup_stream_test.c seedswap_engine/source/nup_stream.c vendor/sha256.c -lpthread \
   -o /tmp/nup_stream_test
timeout 15 /tmp/nup_stream_test
