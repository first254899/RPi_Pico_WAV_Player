#!/bin/bash
# Build test/test_playback.cpp against the PlayAudio of another commit (default: fix/m-issues,
# the code before decoding moved out of the I2S IRQ) and print its results in golden format.
#   test/make_playback_golden.sh [commit] > test/golden/playback_wav.txt
#   RDBUF_SCALE=8 test/make_playback_golden.sh > test/golden/playback_wav_rdbuf8.txt
# RDBUF_SCALE=n builds the old code with an n times larger ReadBuffer (RDBUF_SIZE), so that its
# decoder always had at least one I2S buffer of data and saw the end of the track early: the old
# algorithm without its buffer-size artefacts (shorter fades), which is what the PCM ring provides.
# Runs without sanitizers: the old PlayWav::decode() shifts bytes into the sign bit (UB in C++17,
# reported by UBSan, harmless with GCC), the new WavDecoder doesn't.
set -euo pipefail
ref=${1:-fix/m-issues}
repo=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
tmp=$(mktemp -d)
trap 'git -C "$repo" worktree remove --force "$tmp/wt" >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
git -C "$repo" worktree add --detach "$tmp/wt" "$ref" >/dev/null 2>&1
lib="$tmp/wt/lib/PlayAudio"
scale=${RDBUF_SCALE:-1}
if [ "$scale" != 1 ]; then
    sed -i "s|RDBUF_SIZE = SAMPLES_PER_BUFFER \* 8;|RDBUF_SIZE = SAMPLES_PER_BUFFER * 8 * $scale;|" "$lib/PlayAudio.h"
    grep -q "SAMPLES_PER_BUFFER \* 8 \* $scale;" "$lib/PlayAudio.h"
fi
srcs=$(ls "$lib"/*.cpp | grep -v i2s_audio_init.cpp)
g++ -std=c++17 -O2 -w -I"$lib" -I"$repo/test/stubs_play" -I"$repo/test/stubs" -I"$tmp/wt/lib/fatfs_owner" \
    $srcs "$repo/test/test_playback.cpp" -x c "$repo/test/fatfs_owner_stub.c" -x none -lpthread -o "$tmp/golden"
echo "# test_playback results of $(git -C "$repo" rev-parse --short "$ref") ($ref), RDBUF_SIZE x$scale: file/scenario hash frames buffers [extra]"
"$tmp/golden" --print | grep -E '^[^ ]+/[^ ]+ '
