#!/usr/bin/env bash
# Fallback fonts for the scripts DejaVu (third_party/dejavu-fonts-2.37) does
# not cover, installed into toolchain/ports-root/usr/share/fonts/noto.
# fontconfig finds them under /usr/share/fonts, and WebKit falls back to
# them for characters missing from a page's fonts:
#   - Noto Sans CJK SC: Chinese, Japanese kana and Korean Hangul
#   - Noto Sans Devanagari, Bengali, Tamil and Thai
#   - Noto Color Emoji (colour bitmaps, drawn through FreeType's PNG support)
# All are under the SIL Open Font License 1.1; each licence is installed
# next to the fonts.
source "$(dirname "$0")/../lib.sh"

CJK="https://github.com/notofonts/noto-cjk/raw/Sans2.004"
GF="https://github.com/google/fonts/raw/0971bed9ebd93c249db44ee5a31ec097da47fe24/ofl"
DEST="${PREFIX}/share/fonts/noto"
mkdir -p "${DEST}"

# install_file <url> <sha256> <name>
install_file() {
    cp "$(fetch "$1" "$2" "$3")" "${DEST}/$3"
}

# google_font <family dir> <file in the repository, URL-encoded> <sha256>
#             <sha256 of the family's OFL.txt> <name>
google_font() {
    install_file "${GF}/$1/$2" "$3" "$5"
    install_file "${GF}/$1/OFL.txt" "$4" "LICENSE.${5%.ttf}"
}

install_file "${CJK}/Sans/OTF/SimplifiedChinese/NotoSansCJKsc-Regular.otf" \
    2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b NotoSansCJKsc-Regular.otf
install_file "${CJK}/Sans/OTF/SimplifiedChinese/NotoSansCJKsc-Bold.otf" \
    b5f0d1a190a7f9b43c310a8850630af12553df32c4c050543f9059732d9b4c0a NotoSansCJKsc-Bold.otf
install_file "${CJK}/LICENSE" \
    6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2 LICENSE.NotoSansCJK

google_font notosansdevanagari 'NotoSansDevanagari%5Bwdth,wght%5D.ttf' \
    14ec4af41f27482216d1c2229f417ff9b1425e1babb014e57d1d40d03229853e \
    a216f6f8d85c7228093e0ee5e258d9d377e6671f68acb4db1930b29583d0f331 NotoSansDevanagari.ttf
google_font notosansbengali 'NotoSansBengali%5Bwdth,wght%5D.ttf' \
    dcd42978094e584a849c84a51450eeac40c8826057d566ea6d4b9627a403a05a \
    754f0e221aa7d5a915489f3bf1f20fe53ddc35ab2834a4d91656d78f9622de70 NotoSansBengali.ttf
google_font notosanstamil 'NotoSansTamil%5Bwdth,wght%5D.ttf' \
    aa3a9b321f4b0bb2c40203ffbde9af89713227866e0e13f76e5b9eeea727cf88 \
    f8ff8ce7d0a81bf8d5e121c635ef027250c531f2fd37d5988b8dd6e45f19d7f1 NotoSansTamil.ttf
google_font notosansthai 'NotoSansThai%5Bwdth,wght%5D.ttf' \
    5a1c559bb539583c8a1fd99d1c5b9491e5e14478c9cd2bd0970d5c3096cc9ef8 \
    2e98fd23a52d253db8612cd5942c8f2ff4111b21d2367050fdca91d8ccc374a0 NotoSansThai.ttf
google_font notocoloremoji NotoColorEmoji-Regular.ttf \
    4d82a18d8d95f60ba883ce242bbadbf84a576e987745dd7ba38d71c67cff2d73 \
    ac564676d10054a8445923dfc2dfb13c042d97888bd27c1b6ec6dfe89a9d8d62 NotoColorEmoji-Regular.ttf

echo "[fonts] installed in ${DEST}"
