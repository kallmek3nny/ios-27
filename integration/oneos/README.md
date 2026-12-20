# iOS 27 add-on for OneOS

The add-on is a separate Android package, `org.ios27.oneosaddon`. Open it from
Android's app drawer or from the OneOS carousel's menu after applying
`launcher.patch` to the OneOS source. The patch adds an optional menu entry
when Android can resolve the add-on. Android Back returns to OneOS when the
menu opened it.

The patch was refreshed and checked against OneOS commit
[`1bb0fed`](https://github.com/fahadalijaved/OneOS/commit/1bb0fed) (OneOS 0.5.78).
Apply it to a OneOS checkout with `git apply --check <patch>`, then
`git apply <patch>` (or use `sync-oneos-adapter.py /path/to/OneOS --with-launcher --apply`). A stock OneOS APK can coexist with the add-on and open
independently. An installed OneOS release needs an upstream-signed build to
receive the menu entry through an in-place update.

## Build and download

```sh
./android/gradlew -p android :oneos-addon:assembleDebug :oneos-addon:lintDebug
```

The build emits `oneos-addon-debug.apk` and a separate
`ios27-runtime-compat.apk` under the module's `build/outputs`. The add-on's
catalog pins the compatibility APK's exact size and SHA-256 and uses the
verified Apple CDN URL, length and digest from the repository's simulator
inventory. The 8.05 GB Apple archive downloads on an unmetered connection.
The add-on verifies both downloads before reporting them ready.

For the local kit URL, serve the kit directory on the PC and connect the
phone over USB with Android debugging enabled.

```sh
adb reverse tcp:8277 tcp:8277
python -m http.server 8277 --bind 127.0.0.1 --directory android/oneos-addon/build/outputs/kit
```

Tap **Download compatibility kit**, wait for **SHA-256 verified**, then use
Android's installer if you want to install that APK. Stop the local server
and remove the reverse mapping with `adb reverse --remove tcp:8277` when done.
For a hosted kit, build with `-Pios27KitUrl=https://…/ios27-runtime-compat.apk`
and serve that exact build output at the configured URL.

The Apple download is a Simulator archive. Archive extraction, SpringBoard
initialization and iOS graphics remain separate from the add-on downloader.

---

# OneOS + iOS 27 Integration (`integration/oneos`)

This module integrates our native ARM64 iOS 27 (`24A434` / Darling + `mtlvk` Adreno Vulkan Metal) runtime into [fahadalijaved/OneOS](https://github.com/fahadalijaved/OneOS) as a **non-flashing, rebase-proof guest runtime (`SystemFamily.IOS27` / `ONEOS_GUEST_RUNTIME=ios27`)**.

## Why OneOS + iOS 27 Works So Well

Unlike Android-on-Android GSI guests (which must bind-mount 15 One UI `/data` trees, patch `vold`/`installd`/`APEX`es, and start a second Android `zygote`), our iOS 27 runtime is **pure Linux/Android userspace ELF + Darling Mach-O** living inside a single isolated stage directory:

- **100% CPU & RAM on OneOS:** Once OneOS pauses One UI's `zygote` and `system_server`, the Linux kernel, Adreno Vulkan GPU (`/dev/kgsl-3d0`), Wi-Fi/radio, audio HAL, and hardware input stay online — giving Darling + `mtlvk` + iOS 27 `SpringBoard` full unthrottled cores and 12 GB RAM with zero Android LMKD kills.
- **Zero `/data` or `/apex` bind-mount risk:** The iOS 27 runtime never mounts over `/data/user/0`, `/data/media`, `/data/system`, or `/apex/*`, and never touches `weaver` or `gatekeeper`, making `ONEOS_RETURN_MODE=inplace` fast and clean.
- **Hardware escape hatch preserved:** OneOS's **Volume Up + Volume Down held for 3 seconds** return chord (`ONEOS_RETURN_KEYS=1`) is never disabled and is mirrored redundantly inside `ios27_evdev_hid`.
- **Safe unrooted Android testing:** Every script supports `ONEOS_IOS27_EXEC_MODE=android-userspace` so development and testing stay 100% inside non-root `org.ios27.host` on Android without any risk of bricking a device.

## Rebase-Proof Upstream Sync Strategy

Because `fahadalijaved/OneOS` receives frequent upstream commits and PRs, **99.5% of the iOS 27 integration lives in standalone files** under `integration/oneos/` and leaves upstream `Images.kt` and `SessionEnv.kt` 100% untouched (preserving OneOS's own `:core:model:test` suite without conflicts):

1. `switcher/assets/oneos_switch.sh` — guard preflight and `[5/6]` guest start via `$STAGE/ios27/oneos_ios27_{preflight,switch}.sh` when `$STAGE/ios27/active` or `ONEOS_GUEST_RUNTIME=ios27` is set.
2. `switcher/assets/return_to_oneui.sh` — call `$S/ios27/oneos_ios27_return.sh` early in teardown if present.
3. *(Optional `--with-launcher` / `launcher.patch`)* — add the OneOS carousel menu entry opening `org.ios27.oneosaddon`.

Use `integration/oneos/sync-oneos-adapter.py` against any fresh `git pull` of OneOS:

```bash
# Check whether upstream seams still match cleanly (read-only):
python integration/oneos/sync-oneos-adapter.py /path/to/OneOS --with-launcher --check

# Apply standalone ios27 assets + minimal seam hooks (backs up touched files first):
python integration/oneos/sync-oneos-adapter.py /path/to/OneOS --with-launcher --apply

# Cross-build OneOSIos27Display.dex + ARM64 ios27-evdev-hid + ios27-aaudio-bridge:
python integration/oneos/build-oneos-ios27-artifacts.py

# Stage self-contained on-device OneOS runtime (84 LaunchDaemons + 6 LaunchAngels + manifest.sha256):
python integration/oneos/stage-oneos-ios27.py --serial <SERIAL> --adb-userspace-stage
```

## Layout

| Path | Role |
|---|---|
| `assets/oneos_ios27_preflight.sh` | Safety & integrity preflight (return-key lock, data isolation, battery/temp floor, manifest verification) |
| `assets/oneos_ios27_switch.sh` | Softdog feeder, host SurfaceFlinger live guard, `OneOSIos27Display.dex`, `mtlvk`, DNS, syslog, `ios27-aaudio-bridge`, `ios27-evdev-hid`, and `launch-guest.sh` |
| `assets/launch-guest.sh` | Standalone on-device POSIX `/system/bin/sh` Darling + `launchd_sim` launcher (zero PC/Python required on boot) |
| `assets/oneos_ios27_return.sh` | Clean idempotent teardown of display layer, AAudio, softdog, HID, `mldr`/Darling workers, and Metal before OneOS resumes One UI in-place |
| `display/OneOSIos27Display.java` + `Ios27DisplayMath.java` | Framework-independent SurfaceFlinger BLAST-layer 60 FPS fullscreen presenter with persistent `mmap` ring + Hardware Composer `setMatrix` scaling |
| `native/ios27_evdev_map.h` + `ios27_evdev_hid.c` | ARM64 Linux `/dev/input/event*` Type-B multitouch + hardware key -> `simhid.sock` + 3s VolUp+VolDown escape translator |
| `native/ios27_audio_proto.h` + `ios27_aaudio_bridge.c` | Zero-zygote ARM64 `libaaudio.so` low-latency audio server speaking the `simaudio` `"x86A"` PCM wire protocol |
| `kotlin/Ios27Runtime.kt` | Standalone Kotlin model descriptor (`com.fahadali.oneos.core.model`) for OneOS app integration |
| `build-oneos-ios27-artifacts.py` | Builds `OneOSIos27Display.dex`, ARM64 `ios27-evdev-hid`, and ARM64 `ios27-aaudio-bridge` with SHA-256 manifest |
| `stage-oneos-ios27.py` | Pre-resolves Apple FeatureFlag LaunchDaemons/Angels + `bootstrap.plist` + `sim.env` + `manifest.sha256` for OneOS or safe ADB userspace testing |
| `sync-oneos-adapter.py` | Upstream drift detector & idempotent adapter sync tool (verified against OneOS `1bb0fed`, 0.5.78) |
