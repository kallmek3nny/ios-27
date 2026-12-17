# Cross-compile ios27 for AArch64 Linux on an x86_64 host and run CTest
# through qemu-user. This is a developer convenience lane only:
#
#   * qemu-user is CPU emulation. A pass here is NOT ARM64 CI evidence,
#     NOT Galaxy S25+ evidence, and NOT a measurement of native timing.
#   * qemu-user does not forward guest seccomp filters, Landlock, or
#     execve() of AArch64 helpers without binfmt_misc. Tests that depend on
#     those host features skip or fail here and must still pass on real
#     ARM64 hardware (ubuntu-24.04-arm CI).
#
# Usage (see tools/qemu-arm64-ctest.sh):
#   cmake -S . -B build-arm64 -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64-linux-gnu-qemu.cmake \
#     -DIOS27_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug
#   cmake --build build-arm64 --parallel 2
#   ctest --test-dir build-arm64 --timeout 60 --output-on-failure
#
# Requires: gcc-aarch64-linux-gnu, libc6-dev-arm64-cross, qemu-user-static
# (Debian/Ubuntu package names). The Darwin fixtures are still produced by
# the host clang with --target=arm64-apple-darwin; they are target-neutral.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(IOS27_CROSS_PREFIX "aarch64-linux-gnu-" CACHE STRING "AArch64 cross tool prefix")
set(IOS27_CROSS_SYSROOT "/usr/aarch64-linux-gnu" CACHE PATH "AArch64 target sysroot for qemu -L")

find_program(IOS27_CROSS_CC NAMES ${IOS27_CROSS_PREFIX}gcc REQUIRED)
set(CMAKE_C_COMPILER "${IOS27_CROSS_CC}")
set(CMAKE_ASM_COMPILER "${IOS27_CROSS_CC}")

find_program(IOS27_QEMU_AARCH64 NAMES qemu-aarch64-static qemu-aarch64 REQUIRED)
# -cpu max enables emulated FEAT_PAuth (pointer authentication), which the
# arm64e PAC tests require. Without it pacia/autia are UNDEFINED.
set(CMAKE_CROSSCOMPILING_EMULATOR "${IOS27_QEMU_AARCH64};-cpu;max;-L;${IOS27_CROSS_SYSROOT}")

set(CMAKE_FIND_ROOT_PATH "${IOS27_CROSS_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
