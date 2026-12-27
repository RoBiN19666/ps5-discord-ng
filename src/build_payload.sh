#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$ROOT/out"
STREAM="$ROOT/stream"
EDGE="$ROOT/third_party/edge264"
PREFIX="${DAVE_PREFIX:-$HOME/dave-ps5-test/prefix}"
BUILD="$(mktemp -d "${TMPDIR:-/tmp}/ps5-discord-ng-build.XXXXXX")"
trap 'rm -rf "$BUILD"' EXIT
mkdir -p "$OUT"

export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-$HOME/ps5-payload-sdk}"
export LLVM_CONFIG="${LLVM_CONFIG:-$HOME/bin/llvm-config}"
export PATH="$PS5_PAYLOAD_SDK/bin:$PATH"

CC="$PS5_PAYLOAD_SDK/bin/prospero-clang"
CXX="$PS5_PAYLOAD_SDK/bin/prospero-clang++"

bash "$ROOT/caves/build_caves.sh"
bash "$ROOT/web/embed.sh"

GIT_SHA="$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo dev)"
CFLAGS="-Wall -Wextra -O2 -DDNG_GIT_SHA=\"$GIT_SHA\" -I$HERE -I$STREAM -I$EDGE -I$PREFIX/include"
CXXFLAGS="-Wall -Wextra -O2 -std=c++17 -DDNG_GIT_SHA=\"$GIT_SHA\" -I$HERE -I$STREAM -I$EDGE -I$PREFIX/include"

OBJS=()

for f in main libressl_dyn vault remote_auth qr_svg setup_http presence pad_monitor hbc_patch hermes_ui syslog_pump kmem_lock update_check; do
    "$CC" $CFLAGS -c "$HERE/$f.c" -o "$BUILD/$f.o"
    OBJS+=("$BUILD/$f.o")
done

for f in stream_log stream_avcap stream_ws stream_dave stream_rtp stream_http stream_mp4 stream_pip stream_jpeg discord_ident; do
    "$CC" $CFLAGS -c "$STREAM/$f.c" -o "$BUILD/$f.o"
    OBJS+=("$BUILD/$f.o")
done

# Software H.264 fallback.  VideoDec2 cannot run in a payload process (direct
# memory budget is 0), but the CPU decoder only needs ordinary flexible memory.
"$CC" -O3 -std=gnu11 -flax-vector-conversions -march=znver2 -fPIC \
    -DENODATA=87 -Wno-override-init -w \
    -c "$EDGE/edge264.c" -o "$BUILD/edge264.o"
OBJS+=("$BUILD/edge264.o")

"$CXX" $CXXFLAGS -c "$STREAM/stream_gw.cpp" -o "$BUILD/stream_gw.o"
OBJS+=("$BUILD/stream_gw.o")

"$CXX" $CXXFLAGS -c "$STREAM/stream_view.cpp" -o "$BUILD/stream_view.o"
OBJS+=("$BUILD/stream_view.o")

"$CXX" $CXXFLAGS -c "$STREAM/stream_native.cpp" -o "$BUILD/stream_native.o"
OBJS+=("$BUILD/stream_native.o")

"$CXX" $CXXFLAGS -c "$STREAM/stream_sfx.cpp" -o "$BUILD/stream_sfx.o"
OBJS+=("$BUILD/stream_sfx.o")

"$CXX" $CXXFLAGS -c "$STREAM/stream_notify.cpp" -o "$BUILD/stream_notify.o"
OBJS+=("$BUILD/stream_notify.o")

"$CXX" $CXXFLAGS -c "$STREAM/stream_notify_json.cpp" -o "$BUILD/stream_notify_json.o"
OBJS+=("$BUILD/stream_notify_json.o")

# Discord-style interface cues and the notification icon are embedded as raw
# assets so playback and notifications work without reading the flash FS.
ASSETS_ASM="$BUILD/dng_assets.S"
{
    echo '    .section .rodata'
    echo '    .balign 4'
    for n in user_join user_leave stream_started stream_ended; do
        echo "    .global dng_sfx_${n}"
        echo "dng_sfx_${n}:"
        echo "    .incbin \"$STREAM/sounds/${n}.pcm\""
        echo "    .global dng_sfx_${n}_end"
        echo "dng_sfx_${n}_end:"
    done
    echo '    .global dng_notify_icon'
    echo 'dng_notify_icon:'
    echo "    .incbin \"$STREAM/sounds/discord_notify.png\""
    echo '    .global dng_notify_icon_end'
    echo 'dng_notify_icon_end:'
} > "$ASSETS_ASM"
"$CC" -c "$ASSETS_ASM" -o "$BUILD/dng_assets.o"
OBJS+=("$BUILD/dng_assets.o")

# Route every SDK kernel read/write entry point through kmem_lock.c (see kmem_lock.h).
KMEM_WRAP=""
for s in mdbg_copyout kernel_proc_copyin kernel_get_vmem_protection kernel_set_vmem_protection \
         kernel_mprotect kernel_dynlib_handle kernel_dynlib_resolve kernel_dynlib_mapbase_addr \
         kernel_get_fw_version kernel_get_ucred_authid kernel_set_ucred_authid \
         kernel_get_ucred_caps kernel_set_ucred_caps; do
    KMEM_WRAP="$KMEM_WRAP -Wl,--wrap=$s"
done

"$CXX" "${OBJS[@]}" $KMEM_WRAP \
    "$PREFIX/lib/libdave.a" \
    "$PREFIX/lib/libmlspp.a" \
    "$PREFIX/lib/libhpke.a" \
    "$PREFIX/lib/libbytes.a" \
    "$PREFIX/lib/libtls_syntax.a" \
    "$PREFIX/lib/libopus.a" \
    "$PREFIX/lib/libssl.a" \
    "$PREFIX/lib/libcrypto.a" \
    -lpthread -lkernel_sys \
    -lSceAudioOut -lSceSysmodule -lSceNotification -lScePad -lSceUserService -lSceSystemService \
    -o "$OUT/ps5-discord-ng.elf"

strip --strip-debug "$OUT/ps5-discord-ng.elf"
echo "OK -> out/ps5-discord-ng.elf ($(stat -c %s "$OUT/ps5-discord-ng.elf") bytes)"
