#!/usr/bin/env bash
# shared-mime-info 2.4 for CykOS: the freedesktop.org MIME database in
# /usr/share/mime. GLib (g_content_type_guess) and WebKit's xdgmime read it
# to tell a file's type from its name and contents; without it, a local
# .html file is shown as plain text.
#
# Only data is installed. The database is compiled on the build machine by
# its update-mime-database (from the host's shared-mime-info package), the
# way WebKit's build uses a host unifdef.
source "$(dirname "$0")/../lib.sh"

VER=2.4
ARCHIVE="$(fetch "https://gitlab.freedesktop.org/xdg/shared-mime-info/-/archive/${VER}/shared-mime-info-${VER}.tar.bz2" \
    32dc32ae39ff1c1bf8434dd3b36770b48538a1772bc0298509d034f057005992)"
SRC="$(unpack "${ARCHIVE}" "shared-mime-info-${VER}")"

command -v update-mime-database >/dev/null || {
    echo "[shared-mime-info] update-mime-database is missing on the build machine:" \
         "install the host's shared-mime-info package" >&2
    exit 1
}

# freedesktop.org.xml.in is the database itself; the build only merges
# translations into it, which CykOS does not use.
WORK="${BUILD_ROOT}/shared-mime-info-${VER}-cykos"
rm -rf "${WORK}"
mkdir -p "${WORK}/packages"
cp "${SRC}/data/freedesktop.org.xml.in" "${WORK}/packages/freedesktop.org.xml"
update-mime-database "${WORK}"

# Readers need only the compiled files at the top. The per-type directories
# (text/html.xml...) hold translated descriptions, about 900 small files.
DEST="${PREFIX}/share/mime"
rm -rf "${DEST}"
mkdir -p "${DEST}"
find "${WORK}" -maxdepth 1 -type f -exec cp {} "${DEST}/" \;
echo "[shared-mime-info] ${VER} database installed in ${DEST}"
