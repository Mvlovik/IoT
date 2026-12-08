#!/bin/bash
set -e
cd /opt
V=$(curl -fsSL https://www.openssl.org/source/ | grep -oE 'openssl-3\.5\.[0-9]+\.tar\.gz' | head -1)
echo "VER=$V"
[ -n "$V" ] || { echo "cannot find openssl version"; exit 1; }
[ -f "$V" ] || curl -fsSLO "https://www.openssl.org/source/$V"
D=$(basename "$V" .tar.gz)
[ -d "$D" ] || tar xzf "$V"
cd "$D"
./Configure linux-aarch64 no-shared no-tests no-docs \
  --prefix=/opt/ossl-musl --openssldir=/etc/ssl \
  CC=/opt/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc \
  AR=/opt/aarch64-linux-musl-cross/bin/aarch64-linux-musl-ar \
  RANLIB=/opt/aarch64-linux-musl-cross/bin/aarch64-linux-musl-ranlib \
  >/tmp/ossl-conf.log 2>&1
make -j"$(nproc)" >/tmp/ossl-build.log 2>&1
make install_sw >/tmp/ossl-install.log 2>&1
echo OSSL_OK
ls -l /opt/ossl-musl/lib/libssl.a /opt/ossl-musl/lib/libcrypto.a
