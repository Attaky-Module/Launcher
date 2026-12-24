#!/bin/sh
# Host test for boards/attaky-core/interface.cpp. Usage: test/attaky_core/run.sh
set -e
cd "$(dirname "$0")"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
${CXX:-c++} -std=c++17 -Wall -Wno-c99-designator -fsanitize=undefined -fno-sanitize-recover=all -I. -Istubs \
    -DTFT_BL=14 -DTFT_WIDTH=240 -DTFT_HEIGHT=320 -DTFT_BRIGHT_FREQ=5000 -DTFT_BRIGHT_Bits=8 \
    test_interface.cpp ../../boards/attaky-core/interface.cpp -o "$out/test"
printf '%s\n' pager pager-warm media-io t9-keyboard bottom-keyboard bottom-glitch | xargs -P 6 -n 1 "$out/test"
