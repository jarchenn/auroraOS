# CMake toolchain file: cross-compile for Aurora OS user space (1.1).
#
# Used by tools/toolchain.py for the C++ runtimes (libc++, libc++abi) and
# for LLVM/Clang/LLD themselves. Every program is a static PIE linked with
# user/linker.ld against the Aurora sysroot (newlib + libaurora), exactly
# like the programs tools/userland.py links.
#
# Cache variables (passed with -D by tools/toolchain.py):
#   AURORA_SYSROOT     build/sysroot (headers and libraries)
#   AURORA_LDSCRIPT    user/linker.ld
#   AURORA_LLVM_BIN    directory with clang, clang++, ld.lld, llvm-ar
#   AURORA_CXX_RUNTIME ON once libc++ is in the sysroot
set(CMAKE_SYSTEM_NAME Aurora)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")

# try_compile projects inherit these.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES AURORA_SYSROOT AURORA_LDSCRIPT AURORA_LLVM_BIN AURORA_CXX_RUNTIME AURORA_EXTRA_CXXFLAGS)

if(CMAKE_HOST_WIN32)
  set(_exe ".exe")
else()
  set(_exe "")
endif()
set(CMAKE_C_COMPILER "${AURORA_LLVM_BIN}/clang${_exe}")
set(CMAKE_CXX_COMPILER "${AURORA_LLVM_BIN}/clang++${_exe}")
set(CMAKE_ASM_COMPILER "${AURORA_LLVM_BIN}/clang${_exe}")
set(CMAKE_AR "${AURORA_LLVM_BIN}/llvm-ar${_exe}" CACHE FILEPATH "")
set(CMAKE_RANLIB "${AURORA_LLVM_BIN}/llvm-ranlib${_exe}" CACHE FILEPATH "")
set(CMAKE_LINKER "${AURORA_LLVM_BIN}/ld.lld${_exe}" CACHE FILEPATH "")
set(CMAKE_C_COMPILER_TARGET x86_64-unknown-none-elf)
set(CMAKE_CXX_COMPILER_TARGET x86_64-unknown-none-elf)
set(CMAKE_ASM_COMPILER_TARGET x86_64-unknown-none-elf)

set(_common "-D__aurora__ -D_GNU_SOURCE -fPIE -fno-stack-protector -fno-stack-check -ffunction-sections -fdata-sections -nostdlibinc")
set(CMAKE_C_FLAGS_INIT "${_common} -isystem ${AURORA_SYSROOT}/include")
set(CMAKE_ASM_FLAGS_INIT "${_common} -isystem ${AURORA_SYSROOT}/include")
# libc++ headers come before the C library's (libc++ wraps <stdlib.h> & co.
# with #include_next).
# (Not while the runtimes themselves are built: they use their own headers.)
if(AURORA_CXX_RUNTIME)
  set(_cxxinc "-isystem ${AURORA_SYSROOT}/include/c++/v1")
else()
  set(_cxxinc "")
endif()
set(CMAKE_CXX_FLAGS_INIT "${_common} -nostdinc++ ${_cxxinc} -isystem ${AURORA_SYSROOT}/include ${AURORA_EXTRA_CXXFLAGS}")

set(_ld "-nostdlib -fuse-ld=lld -L${AURORA_SYSROOT}/lib -Wl,-static,-pie,--no-dynamic-linker,-z,text,-z,norelro,-z,max-page-size=0x1000,-z,noexecstack,--build-id=none,--hash-style=sysv,--no-undefined -Wl,-T,${AURORA_LDSCRIPT}")
set(_crt "${AURORA_SYSROOT}/lib/crt0.o")
set(_clibs "${AURORA_SYSROOT}/lib/libaurora.a ${AURORA_SYSROOT}/lib/libc.a ${AURORA_SYSROOT}/lib/libm.a ${AURORA_SYSROOT}/lib/libclang_rt.builtins.a")
if(AURORA_CXX_RUNTIME)
  set(_cxxlibs "${AURORA_SYSROOT}/lib/libc++.a ${AURORA_SYSROOT}/lib/libc++abi.a")
else()
  set(_cxxlibs "")
endif()
set(CMAKE_C_LINK_EXECUTABLE
  "<CMAKE_C_COMPILER> <FLAGS> <CMAKE_C_LINK_FLAGS> <LINK_FLAGS> ${_ld} ${_crt} <OBJECTS> -o <TARGET> <LINK_LIBRARIES> -Wl,--start-group ${_clibs} -Wl,--end-group")
set(CMAKE_CXX_LINK_EXECUTABLE
  "<CMAKE_CXX_COMPILER> <FLAGS> <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> ${_ld} ${_crt} <OBJECTS> -o <TARGET> <LINK_LIBRARIES> -Wl,--start-group ${_cxxlibs} ${_clibs} -Wl,--end-group")

set(CMAKE_FIND_ROOT_PATH "${AURORA_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
