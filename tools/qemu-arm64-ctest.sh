#!/usr/bin/env bash
# Cross-build ios27 for AArch64 Linux and run CTest under qemu-user on an
# x86_64 workstation. Developer convenience only: emulated results are NOT
# ARM64 CI evidence and NOT Galaxy S25+ evidence. See docs/qemu-arm64-lane.md.
#
#   tools/qemu-arm64-ctest.sh [build-dir]
#
# Every step has a hard timeout. The script never needs root after the
# packages are installed and never touches binfmt_misc.
set -euo pipefail

src="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${1:-${src}/build-qemu-arm64}"

for tool in aarch64-linux-gnu-gcc clang; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "qemu-arm64-ctest: missing $tool (apt: gcc-aarch64-linux-gnu libc6-dev-arm64-cross clang)" >&2
        exit 2
    }
done
command -v qemu-aarch64-static >/dev/null 2>&1 || command -v qemu-aarch64 >/dev/null 2>&1 || {
    echo "qemu-arm64-ctest: missing qemu-aarch64 (apt: qemu-user-static)" >&2
    exit 2
}

# Tests excluded from the emulated lane, with the host feature qemu-user
# cannot provide. They are unchanged and still required on real ARM64 CI.
#   seccomp/no_new_privs filters : contained-process-*, contained-native-*,
#                                  contained-service-callbacks
#   execve of AArch64 helper     : contained-process-cli, exec-cli-adversarial,
#                                  service-binding-metadata,
#                                  static-executable-rebases
exclude='^(contained-.*|exec-cli-adversarial|service-binding-metadata|static-executable-rebases)$'

timeout 180s cmake -S "$src" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$src/cmake/toolchains/aarch64-linux-gnu-qemu.cmake" \
    -DIOS27_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug
timeout 900s cmake --build "$build" --parallel 2
timeout 900s ctest --test-dir "$build" --timeout 120 --output-on-failure -E "$exclude"
echo "qemu-arm64-ctest: emulated AArch64 lane passed (excluded: $exclude)"
echo "qemu-arm64-ctest: this is NOT ARM64 hardware or device evidence"
