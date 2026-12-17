# Clang cross-compilation to AArch64 Linux (glibc) on an x86_64 host, run with
# qemu-user. Debian/Ubuntu packages: clang, qemu-user, binutils-aarch64-linux-gnu,
# libc6-dev-arm64-cross, libgcc-13-dev-arm64-cross, libstdc++-13-dev-arm64-cross.
# qemu-user is CPU emulation: a pass is not ARM64 hardware or device evidence.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(DSERVER_CROSS_TRIPLE "aarch64-linux-gnu" CACHE STRING "Target triple")
# Also support a privately extracted Debian/Ubuntu cross toolchain. Clang
# needs the filesystem root, while QEMU expects the target loader's prefix.
if(DEFINED ENV{DSERVER_CROSS_ROOT} AND NOT "$ENV{DSERVER_CROSS_ROOT}" STREQUAL "")
	set(CMAKE_SYSROOT "$ENV{DSERVER_CROSS_ROOT}")
endif()
set(DSERVER_CROSS_SYSROOT "${CMAKE_SYSROOT}/usr/${DSERVER_CROSS_TRIPLE}" CACHE PATH "Target library root for qemu -L")

find_program(DSERVER_CROSS_CLANG NAMES clang clang-18 REQUIRED)
find_program(DSERVER_CROSS_CLANGXX NAMES clang++ clang++-18 REQUIRED)
set(CMAKE_C_COMPILER "${DSERVER_CROSS_CLANG}")
set(CMAKE_CXX_COMPILER "${DSERVER_CROSS_CLANGXX}")
set(CMAKE_ASM_COMPILER "${DSERVER_CROSS_CLANG}")
set(CMAKE_C_COMPILER_TARGET "${DSERVER_CROSS_TRIPLE}")
set(CMAKE_CXX_COMPILER_TARGET "${DSERVER_CROSS_TRIPLE}")
set(CMAKE_ASM_COMPILER_TARGET "${DSERVER_CROSS_TRIPLE}")

find_program(DSERVER_QEMU_AARCH64 NAMES qemu-aarch64-static qemu-aarch64 REQUIRED)
set(CMAKE_CROSSCOMPILING_EMULATOR "${DSERVER_QEMU_AARCH64};-L;${DSERVER_CROSS_SYSROOT}")

set(CMAKE_FIND_ROOT_PATH "${DSERVER_CROSS_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
