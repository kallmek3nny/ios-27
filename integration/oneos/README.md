# OneOS + iOS 27 Integration (`integration/oneos`)

This module integrates our native ARM64 iOS 27 (`24A434` / Darling + `mtlvk` Adreno Vulkan Metal) runtime into [fahadalijaved/OneOS](https://github.com/fahadalijaved/OneOS) as a **non-flashing, rebase-proof guest runtime (`SystemFamily.IOS27` / `ONEOS_GUEST_RUNTIME=ios27`)**.

## Why OneOS + iOS 27 Works So Well

Unlike Android-on-Android GSI guests (which must bind-mount 15 One UI `/data` trees, patch `vold`/`installd`/`APEX`es, and start a second Android `zygote`), our iOS 27 runtime is **pure Linux/Android userspace ELF + Darling Mach-O** living inside a single isolated stage directory:

- **100% CPU & RAM on OneOS:** Once OneOS pauses One UI's `zygote` and `system_server`, the Linux kernel, Adreno Vulkan GPU (`/dev/kgsl-3d0`), Wi-Fi/radio, audio HAL, and hardware input stay online — giving Darling + `mtlvk` + iOS 27 `SpringBoard` full unthrottled cores and 12 GB RAM with zero Android LMKD kills.
- **Zero `/data` or `/apex` bind-mount risk:** The iOS 27 runtime never mounts over `/data/user/0`, `/data/media`, `/data/system`, or `/apex/*`, and never touches `weaver` or `gatekeeper`, making `ONEOS_RETURN_MODE=inplace` fast and clean.
- **Hardware escape hatch preserved:** OneOS's **Volume Up + Volume Down held for 3 seconds** return chord (`ONEOS_RETURN_KEYS=1`) is never disabled and is mirrored redundantly inside `ios27_evdev_hid`.
- **Safe unrooted Android testing:** Every script supports `ONEOS_IOS27_EXEC_MODE=android-userspace` so development and testing stay 100% inside non-root `org.ios27.host` on Android without any risk of bricking a device.

## Rebase-Proof Upstream Sync Strategy

Because `fahadalijaved/OneOS` receives frequent upstream commits and PRs, **99.5% of the iOS 27 integration lives in standalone files** under `integration/oneos/` and only touches **4 minimal anchor seams** in upstream OneOS:

1. `app-android/core/model/.../Images.kt` — add `IOS27` to `enum class SystemFamily`.
2. `app-android/core/model/.../SessionEnv.kt` — allow `"ONEOS_GUEST_RUNTIME" to Regex("android|ios27")` (leaving all `FORBIDDEN` safety keys untouched).
3. `switcher/assets/oneos_switch.sh` — delegate preflight and `[5/6]` guest start to `$STAGE/ios27/oneos_ios27_{preflight,switch}.sh` when `ONEOS_GUEST_RUNTIME=ios27`.
4. `switcher/assets/return_to_oneui.sh` — call `$S/ios27/oneos_ios27_return.sh` early in teardown if present.

Use `integration/oneos/sync-oneos-adapter.py` against any fresh `git pull` of OneOS:

```bash
# Check whether all 4 upstream seams still match cleanly (read-only):
python integration/oneos/sync-oneos-adapter.py /path/to/OneOS --check

# Apply standalone ios27 assets + minimal seam hooks (backs up touched files first):
python integration/oneos/sync-oneos-adapter.py /path/to/OneOS --apply
```

## Layout

| Path | Role |
|---|---|
| `assets/oneos_ios27_preflight.sh` | Safety & integrity preflight (return-key lock, data isolation, battery/temp floor, manifest verification) |
| `assets/oneos_ios27_switch.sh` | Launches & supervises `android-mtlvk`, DNS, syslog, `darlingserver`, `ios27-evdev-hid`, and iOS 27 `launchd_sim` |
| `assets/oneos_ios27_return.sh` | Clean idempotent teardown before OneOS resumes One UI in-place |
| `native/ios27_evdev_map.h` | Pure Linux Type-B multitouch + hardware key -> `simhid.sock` + 3s VolUp+VolDown escape translator (host unit-tested) |
| `native/ios27_evdev_hid.c` | ARM64 Linux `/dev/input/event*` reader feeding `simhid.sock` in fullscreen OneOS mode |
| `kotlin/Ios27Runtime.kt` | Standalone Kotlin model descriptor (`com.fahadali.oneos.core.model`) for OneOS app integration |
| `sync-oneos-adapter.py` | Upstream drift detector & idempotent adapter sync tool |
