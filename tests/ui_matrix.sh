#!/usr/bin/env bash
set -euo pipefail

app=$(realpath "${1:?Pass the Input Etch binary or AppImage path}")
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
export QT_QPA_PLATFORM=xcb APPIMAGE_EXTRACT_AND_RUN=1 XDG_SESSION_TYPE=x11

run() {
    local tag=$1 geometry=$2 scale=$3 font=$4 style=$5 iso=$6 scheme=$7 changed=${8:-}
    printf '%s\n' "UI $tag · $geometry · $scale× · $font · $style · $scheme"
    export XDG_CONFIG_HOME="$temp/$tag" XDG_CACHE_HOME="$temp/cache" XDG_RUNTIME_DIR="$temp/runtime"
    mkdir -p "$XDG_CONFIG_HOME/inputetch" "$XDG_CACHE_HOME"
    mkdir -p -m 700 "$XDG_RUNTIME_DIR"
    printf '{"desktop":false,"key_layout":%s,"custom_layout":true}\n' "$iso" > "$XDG_CONFIG_HOME/inputetch/settings.json"
    QT_SCALE_FACTOR="$scale" INPUTETCH_SMOKE_FONT="$font" INPUTETCH_SMOKE_PALETTE="$scheme" \
        INPUTETCH_SMOKE_PALETTE_CHANGE="$changed" INPUTETCH_SMOKE_PICKERS=1 INPUTETCH_SMOKE_MS=1800 xvfb-run -a -s "-screen 0 ${geometry}x24" \
        "$app" -style "$style" --smoke-test
}
run baseline 1920x1080 1.0 'DejaVu Sans,10' Fusion 0 breeze-light
run serif 1600x900 1.25 'DejaVu Serif,13' Windows 1 breeze-dark
run fractional 1920x1080 1.5 'DejaVu Sans Mono,12' Fusion 0 gruvbox breeze-dark
run compact 1280x720 2.0 'DejaVu Sans,14' Fusion 1 gruvbox
run large 3840x2160 1.75 'DejaVu Serif,16' Windows 1 breeze-light gruvbox
