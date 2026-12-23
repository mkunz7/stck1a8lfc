#!/usr/bin/env bash
# Build xpget.exe for Windows XP (and newer). Needs a Windows-XP-capable Go toolchain, e.g.
#   https://github.com/Quad4-Software/go-legacy-winxp/releases  (set GOXP to its folder)
# Stock Go (>= 1.11) emits binaries that do NOT start on XP.
set -euo pipefail
cd "$(dirname "$0")"
GOXP="${GOXP:-$HOME/Documents/antigravity2/xp_apps/goxp/go-legacy-winxp}"
export PATH="$GOXP/bin:$PATH"
go version | grep -q legacy-winxp || echo "[!] warning: this is not a go-legacy-winxp toolchain; the .exe will not run on XP" >&2

# refresh the embedded Mozilla CA list (verified against curl.se's published SHA-256)
if [[ "${UPDATE_CA:-0}" == "1" ]]; then
  curl -fsSL https://curl.se/ca/cacert.pem -o cacert.pem.new
  want=$(curl -fsSL https://curl.se/ca/cacert.pem.sha256 | cut -d' ' -f1)
  have=$(shasum -a 256 cacert.pem.new | cut -d' ' -f1)
  [[ "$want" == "$have" ]] && mv cacert.pem.new cacert.pem || { echo "CA bundle checksum mismatch"; exit 1; }
fi

go vet ./... && go test ./...
# SSE2 build (Pentium 4 / Atom / anything from ~2001 on). For a Pentium III or older: GO386=softfloat
GOOS=windows GOARCH=386 GO386=sse2 CGO_ENABLED=0 go build -trimpath -ldflags "-s -w" -o xpget.exe .
ls -lh xpget.exe
python3 ../xp_pe_check.py check "${XP_EXPORTS:-$HOME/Documents/antigravity2/xp_apps/xp_sp3_exports.json}" xpget.exe || true
