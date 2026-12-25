#!/bin/sh
# Subsets the app's own OFL fonts (assets/fonts) to what the guide needs, as WOFF2.
# Inter and JetBrains Mono: Latin + all of Cyrillic (U+0400-04FF) + punctuation.
# Barlow Semi Condensed has no Cyrillic at all in the source font, so the page uses it only
# for text that is English in both languages (on-screen labels, recorder keys); build.py
# checks that. TTF copies stay in fonts/ttf for that check.
set -e
SRC=$(dirname "$0")/../../assets/fonts
OUT=$(dirname "$0")/fonts
mkdir -p "$OUT/ttf"
U='U+0020-007E,U+00A0-00FF,U+0131,U+0152-0153,U+02C6,U+02DA,U+02DC,U+0400-04FF,U+2010-2027,U+2030-203A,U+2044,U+20AC,U+2116,U+2122,U+2190-2195,U+21B5,U+2212,U+2248,U+2264-2265,U+25B2,U+25B6,U+25BC,U+25C0,U+2713,U+2715'
sub() {
  pyftsubset "$SRC/$1" --unicodes="$U" --layout-features='kern,liga,calt,tnum,case,ccmp,locl,mark,mkmk' \
    --no-hinting --desubroutinize --output-file="$OUT/ttf/$2.ttf"
  woff2_compress "$OUT/ttf/$2.ttf" >/dev/null
  mv "$OUT/ttf/$2.woff2" "$OUT/$2.woff2"
}
sub Inter-Regular.ttf inter-400
sub Inter-SemiBold.ttf inter-600
sub BarlowSemiCondensed-SemiBold.ttf barlow-600
sub BarlowSemiCondensed-Regular.ttf barlow-400
sub JetBrainsMono-Regular.ttf jbmono-400
ls -l "$OUT" "$OUT/ttf"
