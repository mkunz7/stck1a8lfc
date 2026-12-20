#!/usr/bin/env bash
# ==============================================================================
# bootstrap_deps.sh — Fetches pinned FreeType, HarfBuzz, & MinGW headers needed
# to cross-compile Dual-Mode Standalone Quibble (x64 + IA32->Win64) from scratch.
# ==============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

FT_COMMIT="de8b92dd7ec634e9e2b25ef534c54a3537555c11"
HB_COMMIT="afcae83a064843d71d47624bc162e121cc56c08b"

fetch_git_commit() {
    local dir="$1" url="$2" commit="$3"
    if [[ -d "$dir" && -n "$(ls -A "$dir" 2>/dev/null || true)" ]]; then
        echo "[=] $dir already populated."
        return 0
    fi
    echo "[*] Fetching $dir ($commit) from $url..."
    rm -rf "$dir"
    mkdir -p "$dir"
    git -C "$dir" init -q
    git -C "$dir" remote add origin "$url"
    git -C "$dir" fetch --depth 1 origin "$commit"
    git -C "$dir" checkout -q FETCH_HEAD
    rm -rf "$dir/.git"
}

fetch_git_commit "freetype" "https://gitlab.freedesktop.org/freetype/freetype.git" "$FT_COMMIT"
fetch_git_commit "harfbuzz" "https://github.com/harfbuzz/harfbuzz.git" "$HB_COMMIT"

# Check if MinGW-w64 headers are already installed via Homebrew / apt or local mingw-sysroot
HAVE_MINGW=0
for p in "$ROOT/mingw-sysroot/include" \
         "/opt/homebrew/opt/mingw-w64/toolchain-x86_64/x86_64-w64-mingw32/include" \
         "/usr/local/opt/mingw-w64/toolchain-x86_64/x86_64-w64-mingw32/include" \
         "/usr/x86_64-w64-mingw32/include"; do
    if [[ -f "$p/windows.h" ]]; then
        HAVE_MINGW=1
        echo "[=] Found MinGW-w64 headers at $p"
        break
    fi
done

if [[ "$HAVE_MINGW" -eq 0 ]]; then
    echo "[*] Bootstrapping standalone mingw-w64 headers into $ROOT/mingw-sysroot/include..."
    TMP_MGW="$(mktemp -d)"
    trap 'rm -rf "$TMP_MGW"' EXIT
    git clone --depth 1 --filter=blob:none --sparse https://github.com/mingw-w64/mingw-w64.git "$TMP_MGW/repo"
    git -C "$TMP_MGW/repo" sparse-checkout set mingw-w64-headers
    mkdir -p "$ROOT/mingw-sysroot"
    cp -a "$TMP_MGW/repo/mingw-w64-headers/include" "$ROOT/mingw-sysroot/include"
    cp -a "$TMP_MGW/repo/mingw-w64-headers/crt/"*.h "$ROOT/mingw-sysroot/include/" 2>/dev/null || true
    if [[ -f "$ROOT/mingw-sysroot/include/_mingw.h.in" && ! -f "$ROOT/mingw-sysroot/include/_mingw.h" ]]; then
        sed -e 's/@MINGW_HAS_SECURE_API@/1/g' "$ROOT/mingw-sysroot/include/_mingw.h.in" > "$ROOT/mingw-sysroot/include/_mingw.h"
    fi
    echo "[+] Populated $ROOT/mingw-sysroot/include"
fi

echo "[OK] Quibble build dependencies ready."
