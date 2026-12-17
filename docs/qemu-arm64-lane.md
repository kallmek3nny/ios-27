# emulated AArch64 developer lane (qemu-user)

**Purpose:** let an x86_64 workstation compile ios27 for AArch64 Linux and
execute the native ARM64 tests (W^X image graphs, linked Darwin MH_EXECUTE
fixtures, guest stacks, arm64e PAC fixtures) before pushing to the real
`ubuntu-24.04-arm` CI runner.

**What it is not:** qemu-user is CPU emulation. A pass here is not ARM64
hardware evidence, not Galaxy S25+ evidence and not a timing measurement.
It never replaces the x86_64 + ARM64 CI requirement in
[HANDOFF.md](../HANDOFF.md).

## run

```sh
sudo apt-get install gcc-aarch64-linux-gnu libc6-dev-arm64-cross qemu-user-static clang
tools/qemu-arm64-ctest.sh            # build dir defaults to ./build-qemu-arm64
```

The toolchain file is
[cmake/toolchains/aarch64-linux-gnu-qemu.cmake](../cmake/toolchains/aarch64-linux-gnu-qemu.cmake).
It sets `CMAKE_CROSSCOMPILING_EMULATOR` to
`qemu-aarch64-static -cpu max -L /usr/aarch64-linux-gnu`, so CTest runs each
test binary inside qemu. `-cpu max` enables emulated FEAT_PAuth, which the
arm64e pointer-authentication tests need.

## measured result (2026-11-25, Ubuntu 24.04 x86_64, qemu 8.2.2)

| set | count | result |
| --- | ---: | --- |
| all registered CTest suites (after phase 27c) | 64 | 50 pass, 12 fail, 2 skip without exclusions |
| lane after documented exclusions | 48 | **48/48 pass**, including `arm64e-pac-native`, `dyld-chained-arm64e-native` and the hardware-PAC part of `dyld-shared-cache` |

The excluded tests depend on host-kernel features that qemu-user does not
forward. They are unchanged and must still pass on real ARM64 CI:

| excluded tests | missing under qemu-user |
| --- | --- |
| `contained-process-*`, `contained-native-*`, `contained-service-callbacks` | guest `seccomp` filter installation (`test_process.c` asserts `PR_SET_SECCOMP` succeeds) |
| `contained-process-cli`, `exec-cli-adversarial`, `service-binding-metadata`, `static-executable-rebases` | `execve`/`execveat` of the AArch64 `ios27-loader` helper (no binfmt_misc in the container) |

Native-execution suites that **do** run in the lane include
`native-multi-image-wx`, `compiled-darwin-real-mh-execute`,
`guest-stack-page-size`, `image-graph-page-size`,
`compiled-platform-memory` and `compiled-darwin-initializers`.

## rules

- Do not add exclusions to hide a real failure. An exclusion must name the
  host feature qemu-user lacks.
- Do not cite this lane as device validation in PROGRESS, CEILINGS or PRs.
