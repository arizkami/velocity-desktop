#!/bin/sh
# SphereOS fonts from Google Fonts (github.com/google/fonts, SIL Open Font License 1.1) into data/fonts/:
#   Inter (variable: weight + optical size)   the UI font
#   Google Sans (variable)                    Thai and most other scripts
# Noto Sans CJK comes from the system (Debian/Ubuntu: apt install fonts-noto-cjk).
# scripts/install.sh copies data/fonts/ to <prefix>/share/sphereos/fonts; the apps add that folder to
# fontconfig for themselves, nothing is installed system-wide.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/data/fonts"
BASE=https://raw.githubusercontent.com/google/fonts/main/ofl
mkdir -p "$OUT"
get() {   # get DIR FILE SAVE-AS
  if [ -s "$OUT/$3" ]; then echo "have $3"; return; fi
  echo "fetching $3"
  curl -fL --retry 2 -o "$OUT/$3.part" "$BASE/$1/$(printf %s "$2" | sed 's/\[/%5B/g; s/\]/%5D/g')"
  mv "$OUT/$3.part" "$OUT/$3"
}
get inter 'Inter[opsz,wght].ttf' 'Inter[opsz,wght].ttf'
get inter OFL.txt Inter-OFL.txt
get googlesans 'GoogleSans[GRAD,opsz,wght].ttf' 'GoogleSans[GRAD,opsz,wght].ttf'
get googlesans OFL.txt GoogleSans-OFL.txt
fc-list :lang=zh family 2>/dev/null | grep -q "Noto Sans CJK" || echo "note: Noto Sans CJK isn't installed (apt install fonts-noto-cjk)"
echo "fonts in $OUT"
