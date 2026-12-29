#!/usr/bin/env bash
# Host end-to-end DAVE test for stream/stream_dave.c.
# Fetches the same pinned DAVE/MLS/BoringSSL/json sources as the PS5 build and
# builds a host copy under DAVE_DEPS_DIR/host-prefix.  Does not use the PS5
# toolchain and does not touch the payload libraries.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="${DAVE_DEPS_DIR:-$HOME/dave-ps5-test}"
PREFIX="${DAVE_HOST_PREFIX:-$DEPS/host-prefix}"
BUILD="${DAVE_HOST_BUILD:-$DEPS/host-build}"
mkdir -p "$DEPS" "$PREFIX" "$BUILD"

fetch() {
    [ -d "$1/.git" ] || git init -q "$1"
    [ "$(git -C "$1" rev-parse -q --verify HEAD || true)" = "$3" ] && return 0
    git -C "$1" fetch -q --depth 1 "$2" "$3"
    git -C "$1" checkout -q -f --detach "$3"
}

cd "$DEPS"
fetch libdave   https://github.com/discord/libdave.git   b5463c443df74db75a713c775b09a847621e6d62
fetch mlspp     https://github.com/cisco/mlspp.git       1cc50a124a3bc4e143a787ec934280dc70c1034d
fetch boringssl https://github.com/google/boringssl.git  e9c7cc6aa4d3b755410958b2b9432b3e1e770956
fetch json      https://github.com/nlohmann/json.git     322063822f66533bb81ef8e938fd07e5f6394917

# This pinned mlspp/libdave revision adds -Werror after CMAKE_CXX_FLAGS.
# Keep the host dependency build compatible with newer GCC warning sets.
sed -i 's/-Werror//g' mlspp/CMakeLists.txt libdave/cpp/CMakeLists.txt

cmake -S json -B "$BUILD/json" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DJSON_BuildTests=OFF >/dev/null
cmake --build "$BUILD/json" --target install -j"$(nproc)" >/dev/null

cmake -S boringssl -B "$BUILD/boringssl" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DBUILD_TESTING=OFF \
    -DCMAKE_CXX_FLAGS="-Wno-error=stringop-overflow" >/dev/null
cmake --build "$BUILD/boringssl" --target crypto --target ssl --target bssl \
    -j"$(nproc)" >/dev/null
cmake --install "$BUILD/boringssl" >/dev/null

cmake -S mlspp -B "$BUILD/mlspp" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DTESTING=OFF \
    -DREQUIRE_BORINGSSL=ON -DMLS_CXX_NAMESPACE=mlspp \
    -Dnlohmann_json_DIR="$PREFIX/share/cmake/nlohmann_json" \
    -DOPENSSL_ROOT_DIR="$PREFIX" -DOPENSSL_INCLUDE_DIR="$PREFIX/include" \
    -DOPENSSL_CRYPTO_LIBRARY="$PREFIX/lib/libcrypto.a" \
    -DOPENSSL_SSL_LIBRARY="$PREFIX/lib/libssl.a" \
    -DCMAKE_CXX_FLAGS="-Wno-error" >/dev/null
cmake --build "$BUILD/mlspp" -j"$(nproc)" >/dev/null
cmake --install "$BUILD/mlspp" >/dev/null

cmake -S libdave/cpp -B "$BUILD/libdave" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DTESTING=OFF \
    -DMLSPP_DIR="$PREFIX/share/MLSPP" \
    -Dnlohmann_json_DIR="$PREFIX/share/cmake/nlohmann_json" \
    -DOPENSSL_ROOT_DIR="$PREFIX" -DOPENSSL_INCLUDE_DIR="$PREFIX/include" \
    -DOPENSSL_CRYPTO_LIBRARY="$PREFIX/lib/libcrypto.a" \
    -DOPENSSL_SSL_LIBRARY="$PREFIX/lib/libssl.a" \
    -DREQUIRE_BORINGSSL=ON -DCMAKE_CXX_FLAGS="-Wno-error" >/dev/null
cmake --build "$BUILD/libdave" -j"$(nproc)" >/dev/null
cmake --install "$BUILD/libdave" >/dev/null

cc -O1 -g -I"$ROOT/stream" -I"$PREFIX/include" \
    -c "$ROOT/stream/stream_dave.c" -o "$BUILD/stream_dave_host.o"

c++ -std=c++17 -O1 -g \
    -I"$ROOT/stream" -I"$DEPS/libdave/cpp/test" \
    -I"$PREFIX/include" -I"$PREFIX/include/mlspp" -I"$DEPS/libdave/cpp/src" \
    "$ROOT/probes/dave_e2e_selftest.cpp" \
    "$DEPS/libdave/cpp/test/external_sender.cpp" \
    "$BUILD/stream_dave_host.o" \
    -Wl,--start-group \
    "$PREFIX/lib/libdave.a" "$PREFIX/lib/libmlspp.a" "$PREFIX/lib/libhpke.a" \
    "$PREFIX/lib/libtls_syntax.a" "$PREFIX/lib/libbytes.a" \
    "$PREFIX/lib/libssl.a" "$PREFIX/lib/libcrypto.a" \
    -Wl,--end-group -lpthread -ldl -lm \
    -o "$BUILD/dave_e2e_selftest"

LOG="$BUILD/dave_e2e.log"
if ! "$BUILD/dave_e2e_selftest" >"$LOG" 2>&1; then
    echo "dave e2e failed; tail of log:"
    tail -80 "$LOG"
    exit 1
fi
grep -q '^dave e2e ok$' "$LOG"
echo "dave e2e ok"
