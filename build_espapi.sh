#!/bin/bash
set -e
CXX=/opt/aarch64-linux-musl-cross/bin/aarch64-linux-musl-g++
STRIP=/opt/aarch64-linux-musl-cross/bin/aarch64-linux-musl-strip
OUT=/mnt/c/espapi/build/espapi
mkdir -p /mnt/c/espapi/build
$CXX -std=c++17 -O2 -Wall -Wextra -static \
  -I/opt/ossl-musl/include \
  /mnt/c/espapi/router/src/espapi.cpp \
  -L/opt/ossl-musl/lib -lssl -lcrypto -lpthread -ldl \
  -o "$OUT"
$STRIP "$OUT"
file "$OUT"
ls -l "$OUT"
