#!/usr/bin/env bash
# Builds a naab-lang and naab-gov that need no library but the C library, to run
# on Linux systems from 2022 on. Runs INSIDE an ubuntu:22.04 container, as root;
# package_portable.sh starts it.
#
#   build_portable.sh SOURCE OUT
#
# A program runs on the C library it was built with and on newer ones, so the
# build system is the oldest system the result runs on. SQLite, OpenSSL and
# libffi are linked in from Ubuntu 22.04's own packages. Its curl is too old for
# NAAb (7.85 is needed), so curl is built here from Ubuntu 24.04's source
# package. All four come signed from Ubuntu, with its security fixes as of the
# day this runs.
set -euo pipefail
src="$1"; out="$2"
export DEBIAN_FRONTEND=noninteractive
quiet() { "$@" > /tmp/log 2>&1 || { tail -40 /tmp/log; echo "FAILED: $*"; exit 1; }; }

suites="noble noble-updates noble-security"
mirror=http://archive.ubuntu.com/ubuntu
[ "$(dpkg --print-architecture)" = amd64 ] || mirror=http://ports.ubuntu.com/ubuntu-ports
for s in $suites; do echo "deb-src $mirror $s main"; done > /etc/apt/sources.list.d/noble-src.list
quiet apt-get update
quiet apt-get install -y --no-install-recommends g++ make cmake ninja-build pkg-config \
    dpkg-dev git python3 libssl-dev libsqlite3-dev libffi-dev

mkdir -p /tmp/curl && cd /tmp/curl
quiet apt-get source curl
cd curl-*/
# HTTP and HTTPS are all NAAb speaks. No certificate list is named: curl_egress
# finds the system's when it runs.
quiet ./configure --prefix=/opt/curl --disable-shared --enable-static --with-pic --with-openssl \
    --without-ca-bundle --without-ca-path --without-zlib --without-brotli --without-zstd \
    --without-nghttp2 --without-libidn2 --without-libpsl --without-librtmp --without-libssh \
    --without-libssh2 --disable-ldap --disable-ldaps --disable-manual --disable-ftp --disable-file \
    --disable-dict --disable-telnet --disable-tftp --disable-pop3 --disable-imap --disable-smtp \
    --disable-gopher --disable-rtsp --disable-smb --disable-mqtt --disable-docs
quiet make -j"$(nproc)" -C lib
quiet make -C lib install
quiet make -C include install
quiet make install-pkgconfigDATA
cp COPYING /tmp/curl.txt

git config --global --add safe.directory '*'
# A copy: configuring writes into the source tree (QuickJS's version file).
mkdir /tmp/naab && tar -C "$src" --exclude='./build*' -cf - . | tar -C /tmp/naab -xf -
# Each library by its archive. libffi is found by name, so its archive goes in a
# folder the linker searches first. The libraries' own names stay inside
# (--exclude-libs): a Python that NAAb loads brings its own OpenSSL and SQLite.
lib="/usr/lib/$(dpkg-architecture -qDEB_HOST_MULTIARCH)"
mkdir -p /opt/static && cp "$lib/libffi.a" /opt/static/
cmake -S /tmp/naab -B /tmp/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DOPENSSL_USE_STATIC_LIBS=TRUE -DSQLite3_LIBRARY="$lib/libsqlite3.a" \
    -DCURL_INCLUDE_DIR=/opt/curl/include -DCURL_LIBRARY=/opt/curl/lib/libcurl.a \
    -DCMAKE_EXE_LINKER_FLAGS="-L/opt/static -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL" \
    -DCMAKE_CXX_STANDARD_LIBRARIES="/opt/curl/lib/libcurl.a $lib/libssl.a $lib/libcrypto.a -ldl -lpthread -lm"
ninja -C /tmp/build naab-lang naab-gov
strip /tmp/build/naab-lang /tmp/build/naab-gov

# What it needs from the machine: the C library's own parts and nothing else.
for f in naab-lang naab-gov; do
    other="$(objdump -p "/tmp/build/$f" | awk '/NEEDED/{print $2}' \
        | grep -vE '^(libc|libm|libdl|libpthread|librt|libresolv)\.so\.[0-9]+$|^ld-linux' || true)"
    [ -z "$other" ] || { echo "build_portable.sh: $f still needs $other"; exit 1; }
done
mkdir -p "$out"
cp /tmp/build/naab-lang /tmp/build/naab-gov "$out/"
python3 "$src/.github/scripts/licenses.py" "$out/naab-licenses.txt" \
    --also "curl=/tmp/curl.txt" \
    --also "OpenSSL=/usr/share/common-licenses/Apache-2.0" \
    --also "libffi=/usr/share/doc/libffi-dev/copyright" \
    --also "SQLite=/usr/share/doc/libsqlite3-dev/copyright" \
    --also "GCC's C++ library=/usr/share/doc/libstdc++-11-dev/copyright"
