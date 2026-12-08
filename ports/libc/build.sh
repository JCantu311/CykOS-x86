#!/usr/bin/env bash
# Shared CykOS runtime for ports whose ELF DSOs import libc symbols.
source "$(dirname "$0")/../lib.sh"

OBJECT_DIR="${ROOT}/bin/libc_objs"
if [[ ! -f "${ROOT}/bin/libc.a" || ! -f "${OBJECT_DIR}/dlfcn.o" ]]; then
    echo "[libc] build bin/libc.a with the CykOS cross compiler first" >&2
    exit 1
fi

BUILD="${BUILD_ROOT}/libc-shared"
mkdir -p "${BUILD}" "${PREFIX}/lib" "${CROSS}/sysroot/usr/lib"
OBJECTS=()
for object in "${OBJECT_DIR}"/*.o; do
    [[ "$(basename "${object}")" == "crt0.o" ]] && continue
    OBJECTS+=("${object}")
done

rm -f "${BUILD}/libc-pic.a"
"${AR}" rcs "${BUILD}/libc-pic.a" "${OBJECTS[@]}"
"${CC}" -shared -nostdlib \
    -Wl,--hash-style=sysv \
    -Wl,--no-undefined \
    -Wl,-soname,libc.so.1 \
    -Wl,--whole-archive "${BUILD}/libc-pic.a" -Wl,--no-whole-archive \
    -lgcc -o "${PREFIX}/lib/libc.so.1"

cp "${PREFIX}/lib/libc.so.1" "${CROSS}/sysroot/usr/lib/libc.so.1"
ln -sfn libc.so.1 "${PREFIX}/lib/libc.so"
ln -sfn libc.so.1 "${CROSS}/sysroot/usr/lib/libc.so"
echo "[libc] shared runtime installed in ${PREFIX}/lib"
