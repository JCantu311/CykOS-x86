# CMake toolchain file for CykOS (i686-cykos), for ports built with
#   cmake -DCMAKE_TOOLCHAIN_FILE=toolchain/cykos.cmake
# Compilers come from toolchain/cross; libraries and headers from earlier
# ports are found in toolchain/ports-root/usr (see ports/lib.sh).
set(CMAKE_SYSTEM_NAME CykOS)
set(CMAKE_SYSTEM_PROCESSOR i686)
# Platform/CykOS.cmake: a UNIX system with static executables.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")

get_filename_component(_cykos_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_cykos_bin "${_cykos_root}/toolchain/cross/bin")
set(CMAKE_C_COMPILER "${_cykos_bin}/i686-cykos-gcc")
set(CMAKE_CXX_COMPILER "${_cykos_bin}/i686-cykos-g++")
set(CMAKE_AR "${_cykos_bin}/i686-cykos-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${_cykos_bin}/i686-cykos-ranlib" CACHE FILEPATH "")
set(CMAKE_STRIP "${_cykos_bin}/i686-cykos-strip" CACHE FILEPATH "")

set(CYKOS_PORTS_ROOT "${_cykos_root}/toolchain/ports-root")
set(CMAKE_SYSROOT "${_cykos_root}/toolchain/cross/sysroot")
set(CMAKE_FIND_ROOT_PATH "${CYKOS_PORTS_ROOT}" "${CMAKE_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Static executables only.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "")
set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS FALSE)
set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")

# GStreamer's plugin .pc files (needed by static gst-full builds) are apart.
set(ENV{PKG_CONFIG_LIBDIR} "${CYKOS_PORTS_ROOT}/usr/lib/pkgconfig:${CYKOS_PORTS_ROOT}/usr/share/pkgconfig:${CYKOS_PORTS_ROOT}/usr/lib/gstreamer-1.0/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${CYKOS_PORTS_ROOT}")
set(ENV{PKG_CONFIG_PATH} "")
