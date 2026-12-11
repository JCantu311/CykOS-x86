#!/usr/bin/env bash
# ICU 79.1 for CykOS: static libicuuc, libicui18n and libicuio installed
# into toolchain/ports-root (ports/lib.sh). The data is a file,
# /usr/share/icu/79.1/icudt79l.dat (30 MB), which ICU maps read-only when
# it first needs it; the kernel shares those pages between processes (its
# file cache), so every program using ICU shares one copy. libicudata.a is
# then ICU's small stub.
# ICU's cross build needs a build of the same version for this machine,
# whose tools (genrb, pkgdata, ...) generate the data for CykOS.
source "$(dirname "$0")/../lib.sh"

VER=79.1
ARCHIVE="$(fetch "https://github.com/unicode-org/icu/releases/download/release-${VER}/icu4c-${VER}-sources.tgz" \
    06fa63ecb521048f8082f12ad988f6b678d90cbd88aafce24cbc94902b191d99)"
SRC="$(unpack "${ARCHIVE}" "icu-${VER}")/source"
update_config_sub "${SRC}"
# ICU's generic Unix settings (config/mh-linux) suit CykOS.
sed -i 's/^\*-\*-linux\*|\*-\*-gnu|/*-*-linux*|*-*-cykos*|*-*-gnu|/' "${SRC}/configure"

HOST_BUILD="${BUILD_ROOT}/icu-${VER}-host"
if [[ ! -x "${HOST_BUILD}/bin/pkgdata" ]]; then
    echo "[icu] Building ICU tools for this machine"
    rm -rf "${HOST_BUILD}"
    mkdir -p "${HOST_BUILD}"
    (cd "${HOST_BUILD}" &&
        env -u CC -u CXX -u AR -u RANLIB -u STRIP -u NM -u LD -u CPPFLAGS -u LDFLAGS \
            "${SRC}/configure" --disable-tests --disable-samples --disable-extras \
            --disable-icuio --disable-layoutex &&
        env -u CC -u CXX -u AR -u RANLIB -u STRIP -u NM -u LD -u CPPFLAGS -u LDFLAGS make -j"${JOBS}")
fi

BUILD="${BUILD_ROOT}/icu-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CXXFLAGS="-O2 -std=c++17" CFLAGS="-O2" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --with-cross-build="${HOST_BUILD}" --enable-static --disable-shared \
    --disable-tests --disable-samples --disable-extras --disable-tools \
    --disable-dyload --disable-layoutex --with-data-packaging=archive
make -j"${JOBS}"
make DESTDIR="${PORTS_ROOT}" install
[[ -f "${PREFIX}/share/icu/${VER}/icudt${VER%%.*}l.dat" ]] || { echo "[icu] the data file was not installed" >&2; exit 1; }
# Static users of the .pc files need ICU's C++ runtime.
for pc in "${PREFIX}"/lib/pkgconfig/icu-*.pc; do
    sed -i 's/^Libs\.private:.*/Libs.private: -lstdc++ -lm/' "${pc}"
done
echo "[icu] ${VER} installed in ${PREFIX}"
