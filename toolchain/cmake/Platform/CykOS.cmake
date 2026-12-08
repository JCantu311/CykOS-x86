# CMake platform description for CykOS: a POSIX system whose programs are
# static ELF executables (see toolchain/cykos.cmake).
set(UNIX 1)
set(CYKOS 1)
set(CMAKE_DL_LIBS "")
set(CMAKE_STATIC_LIBRARY_PREFIX "lib")
set(CMAKE_STATIC_LIBRARY_SUFFIX ".a")
set(CMAKE_SHARED_LIBRARY_PREFIX "lib")
set(CMAKE_SHARED_LIBRARY_SUFFIX ".so")
set(CMAKE_EXECUTABLE_SUFFIX "")
set(CMAKE_C_LINK_DYNAMIC_C_FLAGS "")
set(CMAKE_CXX_LINK_DYNAMIC_CXX_FLAGS "")
include(Platform/UnixPaths)
