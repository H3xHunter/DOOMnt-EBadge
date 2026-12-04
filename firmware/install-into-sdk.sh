#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copy the game sources into a JieLi SDK tree. Copies files only: it does not edit any other
# file, build, or flash.
#
# usage: firmware/install-into-sdk.sh [--dry-run] <path to SDK/apps/common/ui/lvgl_v8>
set -euo pipefail

DRY=0
if [[ "${1:-}" == "--dry-run" ]]; then DRY=1; shift; fi
if [[ $# -ne 1 || "$1" == -* ]]; then
    echo "usage: $0 [--dry-run] <path to SDK/apps/common/ui/lvgl_v8>" >&2
    exit 2
fi

target="$1"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [[ ! -d "$target" ]]; then
    echo "error: target directory does not exist: $target" >&2
    exit 1
fi

shopt -s nullglob
files=("$root"/core/*.c "$root"/core/*.h "$root"/firmware/*.c "$root"/firmware/*.h)
if [[ ${#files[@]} -eq 0 ]]; then
    echo "error: no source files found under $root/core and $root/firmware" >&2
    exit 1
fi

for f in "${files[@]}"; do
    if [[ $DRY -eq 1 ]]; then
        echo "[dry-run] would copy ${f#"$root"/} -> $target/"
    else
        cp -v "$f" "$target/"
    fi
done

cat <<'EOF'

Reminder: copying is not enough. Apply the edits listed in firmware/integration.md to
lvgl_main.c, porting/lv_port_indev.c, build/Makefile.mk and lock_wallpaper.h in your SDK,
then build and flash yourself. This script did none of that.
EOF
