#!/bin/sh
# Builds libml2rec.so for ML2, archives the unstripped library under artifacts/symbols/<build-id>/
# for simpleperf and llvm-symbolizer, and copies it, stripped, into the Unity package. ANDROID_NDK
# and ML2REC_MLSDK_DIR point at an NDK and a Magic Leap C SDK in other places.
set -e
cd "$(dirname "$0")/.."
NDK="${ANDROID_NDK:-/Applications/Unity/Hub/Editor/6000.0.37f1/PlaybackEngines/AndroidPlayer/NDK}"

# NDK r23b ships only darwin-x86_64 on macOS (it runs under Rosetta on Apple Silicon).
case "$(uname -s)" in
  Darwin) HOSTS="darwin-$(uname -m) darwin-x86_64" ;;
  *) HOSTS="linux-x86_64" ;;
esac
LLVM_BIN=
for HOST in $HOSTS; do
  if [ -x "$NDK/toolchains/llvm/prebuilt/$HOST/bin/llvm-strip" ]; then
    LLVM_BIN="$NDK/toolchains/llvm/prebuilt/$HOST/bin"
    break
  fi
done
if [ -z "$LLVM_BIN" ]; then
  echo "No LLVM host prebuilt ($HOSTS) in $NDK/toolchains/llvm/prebuilt" >&2
  exit 1
fi

cmake -G Ninja -S native -B native/build/android \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=29 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release \
  ${ML2REC_MLSDK_DIR:+-DML2REC_MLSDK_DIR="$ML2REC_MLSDK_DIR"}
ninja -C native/build/android

LIB=native/build/android/libml2rec.so
BUILD_ID=$("$LLVM_BIN/llvm-readelf" -n "$LIB" | sed -n 's/.*Build ID: *\([0-9a-fA-F]*\).*/\1/p')
if [ -z "$BUILD_ID" ]; then
  echo "$LIB has no NT_GNU_BUILD_ID note" >&2
  exit 1
fi
EXPORTS=$("$LLVM_BIN/llvm-nm" -D --defined-only "$LIB")
LEAKED=$(printf '%s\n' "$EXPORTS" | awk 'NF && $3 !~ /^ml2rec_/')
if [ -n "$LEAKED" ]; then
  echo "$LIB exports unexpected symbols:" >&2
  printf '%s\n' "$LEAKED" >&2
  exit 1
fi
ADDR=$(printf '%s\n' "$EXPORTS" | awk '$3 == "ml2rec_abi_version" { print $1 }')
if [ -z "$ADDR" ]; then
  echo "$LIB does not export ml2rec_abi_version" >&2
  exit 1
fi
WHERE=$("$LLVM_BIN/llvm-symbolizer" --functions=none --obj="$LIB" "0x$ADDR")
case "$WHERE" in
  *capi.cpp:[1-9]*) ;;
  *)
    echo "llvm-symbolizer could not resolve ml2rec_abi_version (0x$ADDR): $WHERE" >&2
    exit 1
    ;;
esac

SYMBOLS="artifacts/symbols/$BUILD_ID"
mkdir -p "$SYMBOLS"
cp "$LIB" "$SYMBOLS/libml2rec.so"

OUT=unity/Packages/io.github.frostyalien.ml2rec/Runtime/Plugins/Android/x86_64
"$LLVM_BIN/llvm-strip" -o "$OUT/libml2rec.so" "$LIB"

echo "Symbols: $SYMBOLS/libml2rec.so ($(wc -c < "$SYMBOLS/libml2rec.so" | tr -d ' ') bytes)"
echo "ml2rec_abi_version: $WHERE"
echo "Stripped: $OUT/libml2rec.so ($(wc -c < "$OUT/libml2rec.so" | tr -d ' ') bytes)"
