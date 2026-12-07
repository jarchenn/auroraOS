# CMake platform module for Aurora OS (1.1, D-1.1-3). Selected by
# CMAKE_SYSTEM_NAME=Aurora in tools/toolchain/aurora.cmake.
#
# Aurora is a POSIX-ish system with static position-independent
# executables only: no shared libraries, no dynamic loader.
set(UNIX 1)
set(AURORA 1)
set(CMAKE_DL_LIBS "")
set(CMAKE_STATIC_LIBRARY_PREFIX "lib")
set(CMAKE_STATIC_LIBRARY_SUFFIX ".a")
set(CMAKE_SHARED_LIBRARY_PREFIX "lib")
set(CMAKE_SHARED_LIBRARY_SUFFIX ".so")
set(CMAKE_EXECUTABLE_SUFFIX "")
set(CMAKE_FIND_LIBRARY_PREFIXES "lib")
set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS FALSE)
