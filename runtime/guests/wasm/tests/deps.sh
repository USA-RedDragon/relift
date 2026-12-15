#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
: "${WASM_DEPS_DIR:?set WASM_DEPS_DIR to a private absolute directory}"
d=$WASM_DEPS_DIR
t=$PWD/third_party
m=$d/mbedtls/library
mkdir -p "$d"
export PYTHONDONTWRITEBYTECODE=1
# fetch.c starts one transfer thread per request. TLS 1.3 uses shared PSA
# state, and curl must see the same mutex-bearing structs as mbed TLS.
export CFLAGS="${CFLAGS:-} -DMBEDTLS_THREADING_C -DMBEDTLS_THREADING_PTHREAD -pthread"
cmake -S "$t/mbedtls" -B "$d/mbedtls" -G Ninja -DCMAKE_C_FLAGS="$CFLAGS" -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF \
    -DGEN_FILES=OFF -DMBEDTLS_FATAL_WARNINGS=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build "$d/mbedtls" --parallel "${JOBS:-4}"
set --
for protocol in DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMB SMTP TELNET TFTP; do
    set -- "$@" "-DCURL_DISABLE_$protocol=ON"
done
cmake -S "$t/curl" -B "$d/curl" -G Ninja -DCMAKE_C_FLAGS="$CFLAGS" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF \
    -DCMAKE_DISABLE_FIND_PACKAGE_Perl=TRUE -DBUILD_EXAMPLES=OFF -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DCURL_DISABLE_INSTALL=ON \
    -DCURL_DISABLE_WEBSOCKETS=OFF -DCURL_USE_PKGCONFIG=OFF -DCURL_USE_OPENSSL=OFF -DCURL_USE_MBEDTLS=ON -DCURL_USE_LIBPSL=OFF \
    -DCURL_USE_LIBSSH2=OFF -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DUSE_NGHTTP2=OFF \
    -DUSE_LIBIDN2=OFF -DMBEDTLS_INCLUDE_DIR="$t/mbedtls/include" -DMBEDTLS_LIBRARY="$m/libmbedtls.a" \
    -DMBEDX509_LIBRARY="$m/libmbedx509.a" -DMBEDCRYPTO_LIBRARY="$m/libmbedcrypto.a" "$@"
cmake --build "$d/curl" --parallel "${JOBS:-4}" --target libcurl_static
${CC:-cc} -std=gnu11 -O1 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 -DSQLITE_THREADSAFE=1 \
    -c "$t/tests/sqlite/sqlite3.c" -o "$d/sqlite3.o"
${CC:-cc} -std=gnu11 -I"$t/curl/include" -I"$t/mbedtls/include" -I"$t/tests/sqlite" guests/wasm/tests/test_deps.c \
    "$d/sqlite3.o" "$d/curl/lib/libcurl.a" "$m/libmbedtls.a" "$m/libmbedx509.a" "$m/libmbedcrypto.a" \
    -lm -lpthread -ldl -o "$d/test_deps"
"$d/test_deps"
