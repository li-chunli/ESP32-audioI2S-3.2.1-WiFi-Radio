#!/bin/sh
set -eu

cd "$(dirname "$0")"
build_dir="$PWD/build"

case "$*" in
  --clean)
    rm -rf -- "$build_dir"
    exit 0
    ;;
  '') ;;
  *)
    printf 'Usage: %s [--clean]\n' "$0" >&2
    exit 2
    ;;
esac

audio_library=ESP32-audioI2S-3.2.1
dependencies="$build_dir/deps"

if [ ! -f "$dependencies/$audio_library/library.properties" ]; then
  mkdir -p "$dependencies"
  tar -xzf "$audio_library.tar.gz" -C "$dependencies"
fi

audio_patch="$PWD/audio-3.2.1-prebuffer.patch"
audio_source="$dependencies/$audio_library"
http_patch="$PWD/audio-3.2.1-http-trace.patch"
peer_patch="$PWD/audio-3.2.1-http-peer.patch"
aac_patch="$PWD/audio-3.2.1-aac-memory.patch"
station_patch="$PWD/audio-3.2.1-station-buffer.patch"
playback_patch="$PWD/audio-3.2.1-playback.patch"
gap_patch="$PWD/audio-3.2.1-hls-gap.patch"
ts_patch="$PWD/audio-3.2.1-hls-ts.patch"
pcm_patch="$PWD/audio-3.2.1-pushed-pcm.patch"
# Later patches can replace lines added by earlier ones.
patch_signature=$(sha256sum "$audio_library.tar.gz" "$audio_patch" "$http_patch" \
  "$peer_patch" "$aac_patch" "$station_patch" "$playback_patch" "$gap_patch" "$ts_patch" "$pcm_patch")
patch_stamp="$audio_source/.radio-patches"
if [ ! -f "$patch_stamp" ] || [ "$(cat "$patch_stamp")" != "$patch_signature" ]; then
  # Build the new revision from the archive even if an older patch is cached.
  scratch=$(mktemp -d "$dependencies/.prebuffer.XXXXXX")
  trap 'rm -rf -- "$scratch"' EXIT
  tar -xzf "$audio_library.tar.gz" -C "$scratch" "$audio_library/src/Audio.cpp" "$audio_library/src/Audio.h" "$audio_library/src/aac_decoder"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$audio_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$http_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$peer_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$aac_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$station_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$playback_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$gap_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$ts_patch"
  patch --batch --forward -p1 -d "$scratch/$audio_library" < "$pcm_patch"
  for file in aac_decoder.cpp libfaad/neaacdec.cpp libfaad/neaacdec.h libfaad/structs.h; do
    mv "$scratch/$audio_library/src/aac_decoder/$file" "$audio_source/src/aac_decoder/$file"
  done
  mv "$scratch/$audio_library/src/Audio.h" "$audio_source/src/Audio.h"
  mv "$scratch/$audio_library/src/Audio.cpp" "$audio_source/src/Audio.cpp"
  printf '%s\n' "$patch_signature" > "$patch_stamp"
fi

ARDUINO_DIRECTORIES_USER="$build_dir/arduino-user" \
  /home/ubuntu/bin/arduino-cli compile \
  --fqbn esp32:esp32:esp32 \
  --board-options PartitionScheme=huge_app,PSRAM=disabled \
  --jobs 4 \
  --library "$dependencies/$audio_library" \
  --build-path "$build_dir/obj" \
  --output-dir "$build_dir" \
  .
