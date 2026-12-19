"""simctl-style CLI controller for a running native iOS 27 session on Android.

Talks to the staged Galaxy host via ADB:
- openurl <url>             Open a URL in Safari or its registered iOS app
- launch <bundle-id>        Launch any installed iOS app via FrontBoard (returns PID)
- terminate <bundle-id>     Terminate a running iOS app via FrontBoard / RunningBoard
- listapps [--json]         List all installed iOS 27 apps via LaunchServices
- container <bundle-id>     Show app bundle & data container paths
- install <local.app>       Upload and install an arm64 iOS Simulator .app bundle
- uninstall <bundle-id>     Uninstall an installed app
- push <bundle-id> ...      Send a local iOS push notification (UNUserNotificationCenter)
- addmedia <file>...        Import local images/videos into the iOS 27 Photos library
- location ...              Simulate GPS coordinates, scenarios, or --clear / --list
- xpcping <service>         Probe a live Mach/XPC service inside the guest
- frontmost [pid...]        Query RunningBoard foreground/scene visibility state
- stderr-progs [LIST]       Enable/clear per-app stderr/os_log capture (ios27-stderr-progs)
- screenshot <path.png>     Capture the current 1206x2622 iOS framebuffer as PNG
- button <name>             Press home | side | lock | volup | voldown | siri | action | appswitcher | shake
- rotate left|right         Rotate iOS device orientation
- orientation <name>        Set portrait | portraitUpsideDown | landscapeLeft | landscapeRight
- biometric <action>        Simulate Face ID: match | nomatch | enroll
- tap <x> <y>               Tap normalized coordinates (0.0..1.0)
- swipe <x1> <y1> <x2> <y2> Smooth interpolated drag gesture across normalized coordinates
- gesture <name>            Named iOS gesture: home | control-center | notifications | back | scroll-down | scroll-up
- sync-network              Inspect live Android network link (IPv4/IPv6/DNS) via ios27_network
- type <text> [--submit]    Send UTF-8 text (and optional Return) via textinput.sock
- stats [--report]          Show live Galaxy S25+ battery/CPU stats or session index
"""

from __future__ import annotations

import argparse
import base64
import io
import json
from pathlib import Path
import plistlib
import secrets
import struct
import subprocess
import sys
import tarfile
import time
import zlib

TOOLS = Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
from ios27_device import KIT, select_device
from ios27_telemetry import sample_device, update_index

PACKAGE = 'org.ios27.host'
DATA_REL = 'files/ios27-device-ui/data'
OPENURL_LOG_REL = f'{DATA_REL}/var/log/x86sim-openurl.log'


def runas_out(serial: str, *cmd: str, timeout: int = 15) -> bytes:
    return subprocess.check_output(
        ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, *cmd],
        timeout=timeout,
    )


def send_hid(serial: str, lines: list[str]) -> None:
    payload = ''.join(l + '\n' for l in lines).encode('utf-8')
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} files/darling/bin/simhid-send {DATA_REL}/simhid.sock'],
        input=payload, check=True, timeout=10,
    )


def send_openurl_line(serial: str, line: str) -> None:
    # Atomic write + rename into x86sim-openurl so watchThread wakes cleanly via inotify.
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} sh -c "mkdir -p {DATA_REL}/tmp && '
         f'cat > {DATA_REL}/tmp/x86sim-openurl.new && '
         f'mv -f {DATA_REL}/tmp/x86sim-openurl.new {DATA_REL}/tmp/x86sim-openurl"'],
        input=(line + '\n').encode('utf-8'), check=True, timeout=10,
    )


def send_openurl_req(serial: str, payload: dict) -> str:
    rid = secrets.token_hex(4)
    send_openurl_line(serial, f'req {rid} {json.dumps(payload, separators=(",", ":"))}')
    return rid


def wait_openurl_result(serial: str, rid: str, timeout_s: float = 35.0) -> dict | None:
    """Poll x86sim-openurl.log for `result <rid> <json>`."""
    prefix = f'result {rid} '
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            tail = runas_out(serial, 'tail', '-n', '40', OPENURL_LOG_REL, timeout=10).decode('utf-8', errors='replace')
            for line in reversed(tail.splitlines()):
                if line.startswith(prefix):
                    try:
                        return json.loads(line[len(prefix):])
                    except json.JSONDecodeError:
                        return {'ok': False, 'raw': line[len(prefix):]}
        except Exception:
            pass
        time.sleep(0.5)
    return None


def openurl_request(serial: str, payload: dict, *, timeout_s: float = 35.0) -> tuple[str, dict | None]:
    rid = send_openurl_req(serial, payload)
    return rid, wait_openurl_result(serial, rid, timeout_s=timeout_s)


def query_frontmost(serial: str, pids: list[int] | None = None, timeout_s: float = 10.0) -> str:
    body = '\n'.join(str(p) for p in (pids or [])) + '\n'
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} sh -c "rm -f {DATA_REL}/tmp/x86sim-frontmost && '
         f'mkdir -p {DATA_REL}/tmp && cat > {DATA_REL}/tmp/x86sim-frontmost.req.new && '
         f'mv -f {DATA_REL}/tmp/x86sim-frontmost.req.new {DATA_REL}/tmp/x86sim-frontmost.req"'],
        input=body.encode('utf-8'), check=True, timeout=10,
    )
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        r = subprocess.run(
            ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'sh', '-c',
             f'test -f {DATA_REL}/tmp/x86sim-frontmost && cat {DATA_REL}/tmp/x86sim-frontmost'],
            capture_output=True, timeout=5,
        )
        if r.returncode == 0 and r.stdout:
            return r.stdout.decode('utf-8', errors='replace')
        time.sleep(0.4)
    return ''


def upload_directory_tar(serial: str, local_dir: Path, remote_parent_rel: str) -> str:
    """Stream a local directory (e.g. Foo.app) into the device data container via base64 gzipped USTAR."""
    exec_name = None
    info_plist = local_dir / 'Info.plist'
    if info_plist.is_file():
        try:
            exec_name = plistlib.loads(info_plist.read_bytes()).get('CFBundleExecutable')
        except Exception:
            exec_name = None

    def fix_perms(ti: tarfile.TarInfo) -> tarfile.TarInfo:
        if ti.isdir():
            ti.mode = 0o755
        elif exec_name and Path(ti.name).name == exec_name:
            ti.mode = 0o755
        elif ti.mode & 0o111:
            ti.mode = 0o755
        else:
            ti.mode = 0o644
        return ti

    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w:gz', format=tarfile.USTAR_FORMAT) as tf:
        tf.add(local_dir, arcname=local_dir.name, filter=fix_perms)
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} sh -c "mkdir -p {remote_parent_rel} && base64 -d | tar -xozf - -C {remote_parent_rel}"'],
        input=base64.b64encode(buf.getvalue()), check=True, timeout=120,
    )
    return f'{remote_parent_rel}/{local_dir.name}'


def upload_file(serial: str, local_file: Path, remote_rel: str) -> None:
    parent = remote_rel.rsplit('/', 1)[0]
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} sh -c "mkdir -p {parent} && base64 -d > {remote_rel}"'],
        input=base64.b64encode(local_file.read_bytes()), check=True, timeout=60,
    )


def build_push_payload(title: str | None, body: str | None, *,
                       subtitle: str | None = None, badge: int | None = None,
                       sound: str | None = None) -> dict:
    alert: dict[str, str] = {}
    if title:
        alert['title'] = title
    if subtitle:
        alert['subtitle'] = subtitle
    if body:
        alert['body'] = body
    aps: dict[str, object] = {'alert': alert or {'body': 'Notification'}}
    if badge is not None:
        aps['badge'] = badge
    if sound:
        aps['sound'] = sound
    return {'aps': aps}


def parse_sfbr_header(hdr: bytes) -> dict | None:
    """Parse the first 272 bytes of SimFramebuffer's SFBR v1/v2 ring header."""
    if len(hdr) < 272 or hdr[:4] != b'SFBR':
        return None
    version, nslots, slot_bytes = struct.unpack_from('<III', hdr, 4)
    if version not in (1, 2) or nslots != 4 or slot_bytes <= 0 or (slot_bytes & 4095) != 0:
        return None
    seq, latest = struct.unpack_from('<QI', hdr, 32)
    if seq == 0 or latest >= nslots:
        return None
    slot_seq, _time_ns, w, h, stride, age_us = struct.unpack_from('<QQIIII', hdr, 64 + latest * 32)
    if slot_seq != seq or w <= 0 or h <= 0 or stride < w * 4 or stride * h > slot_bytes:
        return None
    producer, = struct.unpack_from('<Q', hdr, 264)
    return {
        'version': version,
        'slot_bytes': slot_bytes,
        'seq': seq,
        'latest': latest,
        'width': w,
        'height': h,
        'stride': stride,
        'age_us': age_us,
        'producer': producer,
    }


def encode_bgra_png(buf: bytes | memoryview, w: int, h: int, stride: int, *,
                    orientation: str = 'portrait') -> bytes:
    """Encode BGRA rows to RGB PNG, optionally rotating upright for device orientation."""
    mv = memoryview(buf)
    if orientation not in ('portrait', 'portraitUpsideDown', 'landscapeLeft', 'landscapeRight', ''):
        orientation = 'portrait'

    if orientation in ('portrait', ''):
        rows = []
        for y in range(h):
            row = mv[y * stride : y * stride + w * 4]
            rgb = bytearray(w * 3)
            rgb[0::3] = row[2::4]
            rgb[1::3] = row[1::4]
            rgb[2::3] = row[0::4]
            rows.append(b'\x00' + bytes(rgb))
        out_w, out_h = w, h
    elif orientation == 'portraitUpsideDown':
        rows = []
        for y in range(h - 1, -1, -1):
            row = mv[y * stride : y * stride + w * 4]
            rgb = bytearray(w * 3)
            # Reverse x order
            for x in range(w):
                src = (w - 1 - x) * 4
                dst = x * 3
                rgb[dst] = row[src + 2]
                rgb[dst + 1] = row[src + 1]
                rgb[dst + 2] = row[src]
            rows.append(b'\x00' + bytes(rgb))
        out_w, out_h = w, h
    else:
        # Quarter-turn rotation: landscapeRight = 90° CW, landscapeLeft = 90° CCW
        # Try fast numpy/PIL path if installed; fall back to pure Python.
        out_w, out_h = h, w
        try:
            import numpy as np  # type: ignore
            arr = np.frombuffer(mv[:stride * h], dtype=np.uint8).reshape((h, stride))
            bgra = arr[:, :w * 4].reshape((h, w, 4))
            rgb_arr = bgra[:, :, [2, 1, 0]]
            rot = np.rot90(rgb_arr, k=-1 if orientation == 'landscapeRight' else 1)
            rot = np.ascontiguousarray(rot)
            rows = [b'\x00' + rot[y].tobytes() for y in range(out_h)]
        except Exception:
            rows = []
            for y in range(out_h):
                rgb = bytearray(out_w * 3)
                for x in range(out_w):
                    if orientation == 'landscapeRight':
                        sx, sy = y, h - 1 - x
                    else:
                        sx, sy = w - 1 - y, x
                    off = sy * stride + sx * 4
                    dst = x * 3
                    rgb[dst] = mv[off + 2]
                    rgb[dst + 1] = mv[off + 1]
                    rgb[dst + 2] = mv[off]
                rows.append(b'\x00' + bytes(rgb))

    idat = zlib.compress(b''.join(rows), 3)

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack('>IIBBBBB', out_w, out_h, 8, 2, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', idat) + chunk(b'IEND', b'')


def unrotate_point(x: float, y: float, orientation: str) -> tuple[float, float]:
    """Map normalized upright display coordinates (0..1) back to raw portrait panel coordinates."""
    if orientation == 'portraitUpsideDown':
        return (1.0 - x, 1.0 - y)
    if orientation == 'landscapeRight':
        # Inverse of np.rot90(..., k=-1) (90 deg CW): raw (px, py) -> disp (1 - py, px)
        return (y, 1.0 - x)
    if orientation == 'landscapeLeft':
        # Inverse of np.rot90(..., k=+1) (90 deg CCW): raw (px, py) -> disp (py, 1 - px)
        return (1.0 - y, x)
    return (x, y)


def read_orientation(serial: str) -> str:
    r = subprocess.run(
        ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'sh', '-c',
         f'test -f {DATA_REL}/orientation && cat {DATA_REL}/orientation || true'],
        capture_output=True, timeout=8,
    )
    if r.returncode != 0:
        return 'portrait'
    val = r.stdout.decode('utf-8', errors='replace').strip()
    return val if val in ('portrait', 'portraitUpsideDown', 'landscapeLeft', 'landscapeRight') else 'portrait'


def capture_png(serial: str, out_path: Path, *, auto_orient: bool = False) -> tuple[int, int]:
    """Capture the latest live iOS 27 frame from framebuffer.ring (0ms lag) or framebuffer.bgra."""
    orient = read_orientation(serial) if auto_orient else 'portrait'

    # 1. Fast path: read the exact latest completed slot from SFBR v1/v2 framebuffer.ring
    ring_rel = f'{DATA_REL}/framebuffer.ring'
    for _ in range(2):
        hdr_res = subprocess.run(
            ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'head', '-c', '272', ring_rel],
            capture_output=True, timeout=10,
        )
        info = parse_sfbr_header(hdr_res.stdout) if hdr_res.returncode == 0 else None
        if not info:
            break
        skip_4k = 1 + info['latest'] * (info['slot_bytes'] // 4096)
        need_bytes = info['stride'] * info['height']
        count_4k = (need_bytes + 4095) // 4096
        px_res = subprocess.run(
            ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'dd',
             f'if={ring_rel}', 'bs=4096', f'skip={skip_4k}', f'count={count_4k}', 'status=none'],
            capture_output=True, timeout=20,
        )
        if px_res.returncode != 0 or len(px_res.stdout) < need_bytes:
            break
        hdr_after = subprocess.run(
            ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'head', '-c', '272', ring_rel],
            capture_output=True, timeout=10,
        )
        info2 = parse_sfbr_header(hdr_after.stdout) if hdr_after.returncode == 0 else None
        if info2 and info2['latest'] == info['latest'] and info2['seq'] == info['seq'] and info2['producer'] == info['producer']:
            png = encode_bgra_png(px_res.stdout[:need_bytes], info['width'], info['height'], info['stride'],
                                  orientation=orient)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(png)
            return len(png), int(info['seq'])

    # 2. Fallback: atomic framebuffer.bgra snapshot
    raw = runas_out(serial, 'cat', f'{DATA_REL}/framebuffer.bgra', timeout=20)
    if len(raw) < 16:
        raise RuntimeError('framebuffer.ring and framebuffer.bgra missing or too small')
    w, h, stride, seq = struct.unpack_from('<IIII', raw, 0)
    if w == 0 or h == 0 or len(raw) < 16 + stride * h:
        raise RuntimeError(f'invalid framebuffer header {w}x{h} stride={stride} seq={seq}')
    png = encode_bgra_png(memoryview(raw)[16:], w, h, stride, orientation=orient)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(png)
    return len(png), seq


_HID_SHIFT = 225  # USB HID Left Shift (0xE1)
_HID_ASCII_MAP: dict[str, tuple[int, bool]] = {
    **{chr(ord('a') + i): (4 + i, False) for i in range(26)},
    **{chr(ord('A') + i): (4 + i, True) for i in range(26)},
    '1': (30, False), '!': (30, True),
    '2': (31, False), '@': (31, True),
    '3': (32, False), '#': (32, True),
    '4': (33, False), '$': (33, True),
    '5': (34, False), '%': (34, True),
    '6': (35, False), '^': (35, True),
    '7': (36, False), '&': (36, True),
    '8': (37, False), '*': (37, True),
    '9': (38, False), '(': (38, True),
    '0': (39, False), ')': (39, True),
    '\n': (40, False), '\r': (40, False),
    '\b': (42, False), '\t': (43, False), ' ': (44, False),
    '-': (45, False), '_': (45, True),
    '=': (46, False), '+': (46, True),
    '[': (47, False), '{': (47, True),
    ']': (48, False), '}': (48, True),
    '\\': (49, False), '|': (49, True),
    ';': (51, False), ':': (51, True),
    "'": (52, False), '"': (52, True),
    '`': (53, False), '~': (53, True),
    ',': (54, False), '<': (54, True),
    '.': (55, False), '>': (55, True),
    '/': (56, False), '?': (56, True),
}


def build_hid_type_lines(text: str, *, submit: bool = False) -> list[str]:
    """Convert ASCII text into SimulatorHID `key down`/`key up` commands."""
    lines: list[str] = []
    for ch in text:
        entry = _HID_ASCII_MAP.get(ch)
        if not entry:
            continue
        usage, shift = entry
        if shift:
            lines.append(f'key down {_HID_SHIFT}')
        lines.append(f'key down {usage}')
        lines.append(f'key up {usage}')
        if shift:
            lines.append(f'key up {_HID_SHIFT}')
    if submit:
        lines.extend(('key down 40', 'key up 40'))
    return lines


def send_text(serial: str, text: str, *, submit: bool = False) -> None:
    b64 = base64.b64encode(text.encode('utf-8')).decode('ascii')
    payload = f'+{b64}\n' + ('r\n' if submit else '')
    r = subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} files/darling/bin/simhid-send {DATA_REL}/textinput.sock'],
        input=payload, text=True, capture_output=True, timeout=10,
    )
    if r.returncode == 0:
        return
    # Headless sessions do not run the Android textinput bridge; fall back to
    # virtual USB HID keyboard events on simhid.sock.
    lines = build_hid_type_lines(text, submit=submit)
    if not lines:
        raise RuntimeError(f'textinput.sock unavailable and no HID mapping for {text!r}')
    send_hid(serial, lines)


NAMED_GESTURES: dict[str, tuple[float, float, float, float, str, int]] = {
    'home': (0.50, 0.99, 0.50, 0.45, 'bottom', 10),
    'control-center': (0.88, 0.02, 0.88, 0.45, 'top', 10),
    'notifications': (0.25, 0.02, 0.25, 0.65, 'top', 10),
    'back': (0.02, 0.50, 0.65, 0.50, 'left', 10),
    'scroll-down': (0.50, 0.72, 0.50, 0.25, 'none', 10),
    'scroll-up': (0.50, 0.25, 0.50, 0.72, 'none', 10),
}


def build_swipe_lines(x1: float, y1: float, x2: float, y2: float, *,
                      steps: int = 10, edge: str = 'none') -> list[str]:
    """Generate SimulatorHID touch down/move.../up commands for a smooth drag."""
    steps = max(1, int(steps))
    if edge not in ('none', 'top', 'bottom', 'left', 'right'):
        raise ValueError(f'invalid edge: {edge}')
    def clamp(v: float) -> float:
        return max(0.0, min(1.0, float(v)))
    sx, sy, ex, ey = clamp(x1), clamp(y1), clamp(x2), clamp(y2)
    lines = [f'touch down {sx:.6f} {sy:.6f} {edge}']
    for i in range(1, steps + 1):
        t = i / steps
        cx = sx + (ex - sx) * t
        cy = sy + (ey - sy) * t
        lines.append(f'touch move {cx:.6f} {cy:.6f} {edge}')
    lines.append(f'touch up {ex:.6f} {ey:.6f} {edge}')
    return lines


def send_swipe(serial: str, x1: float, y1: float, x2: float, y2: float, *,
               steps: int = 10, duration_ms: int = 240, edge: str = 'none') -> None:
    lines = build_swipe_lines(x1, y1, x2, y2, steps=steps, edge=edge)
    delay = max(0.008, (duration_ms / 1000.0) / max(1, len(lines) - 1))
    for i, line in enumerate(lines):
        send_hid(serial, [line])
        if i + 1 < len(lines):
            time.sleep(delay)


def format_apps_table(apps: dict[str, dict]) -> str:
    rows = []
    for bid in sorted(apps):
        info = apps[bid] or {}
        name = (info.get('CFBundleDisplayName') or info.get('CFBundleExecutable') or '').strip('\u200e\u200f\ufeff ')
        kind = info.get('ApplicationType') or ''
        rows.append(f'{bid:<44s} {kind:<8s} {name}')
    return '\n'.join(rows)


def main(argv: list[str] | None = None) -> None:
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    if hasattr(sys.stderr, 'reconfigure'):
        sys.stderr.reconfigure(encoding='utf-8', errors='replace')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', help='ADB device serial')
    parser.add_argument('--kit', type=Path, default=KIT)
    sub = parser.add_subparsers(dest='cmd', required=True)

    p_url = sub.add_parser('openurl', help='open a URL in Safari or its handler app')
    p_url.add_argument('url')

    p_app = sub.add_parser('launch', help='launch an iOS app by bundle identifier')
    p_app.add_argument('bundle_id')
    p_app.add_argument('--terminate', action='store_true', help='terminate running instance first')
    p_app.add_argument('--stdout', help='device-relative path for stdout capture (e.g. tmp/app.out)')
    p_app.add_argument('--stderr', help='device-relative path for stderr capture (e.g. tmp/app.err)')
    p_app.add_argument('--arg', action='append', default=[], help='argument to pass to the app')
    p_app.add_argument('--fire-and-forget', action='store_true', help='do not wait for FrontBoard reply')

    p_term = sub.add_parser('terminate', help='terminate a running iOS app')
    p_term.add_argument('bundle_id')

    p_list = sub.add_parser('listapps', help='list all installed iOS 27 apps')
    p_list.add_argument('--json', action='store_true', dest='as_json')

    p_cont = sub.add_parser('container', help='show app bundle and data container paths')
    p_cont.add_argument('bundle_id')

    p_inst = sub.add_parser('install', help='upload and install a local arm64 simulator .app bundle')
    p_inst.add_argument('app_bundle', type=Path)

    p_uninst = sub.add_parser('uninstall', help='uninstall an installed app by bundle identifier')
    p_uninst.add_argument('bundle_id')

    p_push = sub.add_parser('push', help='send a local iOS push notification to an app')
    p_push.add_argument('bundle_id')
    p_push.add_argument('--title', help='notification title')
    p_push.add_argument('--subtitle', help='notification subtitle')
    p_push.add_argument('--body', help='notification body')
    p_push.add_argument('--badge', type=int, help='app icon badge number')
    p_push.add_argument('--sound', help='sound name (e.g. default)')
    p_push.add_argument('--payload', type=Path, help='raw JSON payload file with {"aps": ...}')

    p_media = sub.add_parser('addmedia', help='import images/videos into the iOS 27 Photos library')
    p_media.add_argument('files', nargs='+', type=Path)

    p_loc = sub.add_parser('location', help='simulate GPS coordinates, scenarios, --list, or --clear')
    p_loc.add_argument('lat', type=float, nargs='?')
    p_loc.add_argument('lon', type=float, nargs='?')
    p_loc.add_argument('--clear', action='store_true')
    p_loc.add_argument('--list', action='store_true', dest='list_scenarios')
    p_loc.add_argument('--scenario', help='run a built-in Apple CoreLocation scenario by name')

    p_xpc = sub.add_parser('xpcping', help='ping a Mach/XPC service inside the guest')
    p_xpc.add_argument('service')

    p_fm = sub.add_parser('frontmost', help='query RunningBoard frontmost app & scene visibility')
    p_fm.add_argument('pids', nargs='*', type=int)

    p_sp = sub.add_parser('stderr-progs', help='set or clear data/tmp/ios27-stderr-progs')
    p_sp.add_argument('programs', nargs='?', help='comma-separated process names (append + for debug)')
    p_sp.add_argument('--clear', action='store_true')

    p_shot = sub.add_parser('screenshot', help='capture current iOS framebuffer to PNG (instant SFBR ring)')
    p_shot.add_argument('output', type=Path)
    p_shot.add_argument('--orient', action='store_true', help='auto-rotate PNG upright using <data>/orientation')

    p_btn = sub.add_parser('button', help='press a hardware button or trigger a system action')
    p_btn.add_argument('name', choices=(
        'home', 'side', 'lock', 'volup', 'voldown', 'siri', 'action', 'appswitcher', 'shake',
    ))

    p_rot = sub.add_parser('rotate', help='rotate device orientation left or right')
    p_rot.add_argument('direction', choices=('left', 'right'))

    p_ori = sub.add_parser('orientation', help='get or set iOS device orientation')
    p_ori.add_argument('value', nargs='?', default=None, choices=(
        'portrait', 'portraitUpsideDown', 'landscapeLeft', 'landscapeRight',
    ))

    p_bio = sub.add_parser('biometric', help='simulate Face ID match, nomatch, or enroll')
    p_bio.add_argument('action', choices=('match', 'nomatch', 'enroll'))

    p_tap = sub.add_parser('tap', help='tap normalized coordinates (0.0..1.0)')
    p_tap.add_argument('x', type=float)
    p_tap.add_argument('y', type=float)
    p_tap.add_argument('--orient', action='store_true', help='interpret (x, y) in upright oriented coordinates')

    p_swipe = sub.add_parser('swipe', help='smooth drag gesture between normalized coordinates')
    p_swipe.add_argument('x1', type=float)
    p_swipe.add_argument('y1', type=float)
    p_swipe.add_argument('x2', type=float)
    p_swipe.add_argument('y2', type=float)
    p_swipe.add_argument('--steps', type=int, default=10)
    p_swipe.add_argument('--duration', type=int, default=240, help='total drag duration in ms')
    p_swipe.add_argument('--edge', choices=('none', 'top', 'bottom', 'left', 'right'), default='none')
    p_swipe.add_argument('--orient', action='store_true', help='interpret coordinates in upright oriented space')

    p_gest = sub.add_parser('gesture', help='perform a named iOS 27 gesture')
    p_gest.add_argument('name', choices=tuple(NAMED_GESTURES.keys()))

    sub.add_parser('sync-network', help='inspect current Android network link & DNS configuration')

    p_type = sub.add_parser('type', help='type text into the active iOS text field')
    p_type.add_argument('text')
    p_type.add_argument('--submit', action='store_true')

    p_stats = sub.add_parser('stats', help='show live Galaxy battery/CPU stats or session index')
    p_stats.add_argument('--report', action='store_true')

    args = parser.parse_args(argv)
    tdir = args.kit.resolve() / 'telemetry'

    if args.cmd == 'stats' and args.report:
        md = tdir / 'battery-cpu-index.md'
        print(md.read_text(encoding='utf-8', errors='replace') if md.is_file() else f'No index at {md}')
        return

    serial = select_device(args.serial)

    if args.cmd == 'openurl':
        send_openurl_line(serial, args.url)
        print(f'Sent openurl: {args.url}')
    elif args.cmd == 'launch':
        if args.fire_and_forget and not (args.stdout or args.stderr or args.terminate or args.arg):
            send_openurl_line(serial, f'app {args.bundle_id}')
            print(f'Launched app: {args.bundle_id}')
        else:
            req: dict[str, object] = {'cmd': 'launch', 'bundle': args.bundle_id}
            if args.terminate:
                req['terminate'] = True
            if args.stdout:
                req['stdout'] = args.stdout
            if args.stderr:
                req['stderr'] = args.stderr
            if args.arg:
                req['args'] = args.arg
            rid, res = openurl_request(serial, req, timeout_s=40.0)
            print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'terminate':
        rid, res = openurl_request(serial, {'cmd': 'terminate', 'bundle': args.bundle_id}, timeout_s=20.0)
        print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'listapps':
        rid, res = openurl_request(serial, {'cmd': 'listapps'}, timeout_s=25.0)
        if not res or not res.get('ok'):
            print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
            raise SystemExit(1)
        if args.as_json:
            print(json.dumps(res['apps'], indent=2))
        else:
            print(format_apps_table(res['apps']))
            print(f'\nTotal: {len(res["apps"])} installed app(s)')
    elif args.cmd == 'container':
        rid, res = openurl_request(serial, {'cmd': 'container', 'bundle': args.bundle_id}, timeout_s=20.0)
        print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'install':
        bundle = args.app_bundle.resolve(strict=True)
        if not bundle.is_dir() or bundle.suffix != '.app':
            parser.error(f'expected an .app bundle directory: {bundle}')
        stage_dir = f'{DATA_REL}/tmp/install-{secrets.token_hex(4)}'
        staged_rel = upload_directory_tar(serial, bundle, stage_dir)
        guest_abs = f'/Volumes/SystemRoot/data/user/0/{PACKAGE}/{staged_rel}'
        send_openurl_line(serial, f'install {guest_abs}')
        print(f'Uploaded {bundle.name} -> {guest_abs} and requested install')
    elif args.cmd == 'uninstall':
        send_openurl_line(serial, f'uninstall {args.bundle_id}')
        print(f'Requested uninstall: {args.bundle_id}')
    elif args.cmd == 'push':
        if args.payload:
            payload = json.loads(args.payload.read_text(encoding='utf-8'))
        else:
            payload = build_push_payload(args.title, args.body, subtitle=args.subtitle,
                                         badge=args.badge, sound=args.sound)
        rid, res = openurl_request(serial, {'cmd': 'push', 'bundle': args.bundle_id, 'payload': payload}, timeout_s=20.0)
        print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'addmedia':
        stage = f'tmp/media-{secrets.token_hex(4)}'
        rel_paths = []
        for f in args.files:
            src = f.resolve(strict=True)
            remote_rel = f'{DATA_REL}/{stage}/{src.name}'
            upload_file(serial, src, remote_rel)
            rel_paths.append(f'{stage}/{src.name}')
        rid, res = openurl_request(serial, {'cmd': 'addmedia', 'paths': rel_paths}, timeout_s=30.0)
        print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'location':
        if args.clear:
            req = {'cmd': 'location', 'clear': True}
        elif args.list_scenarios:
            req = {'cmd': 'location', 'list': True}
        elif args.scenario:
            req = {'cmd': 'location', 'scenario': args.scenario}
        else:
            if args.lat is None or args.lon is None:
                parser.error('specify lat lon, --scenario NAME, --list, or --clear')
            req = {'cmd': 'location', 'lat': args.lat, 'lon': args.lon}
        rid, res = openurl_request(serial, req, timeout_s=20.0)
        print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'xpcping':
        rid, res = openurl_request(serial, {'cmd': 'xpcping', 'service': args.service}, timeout_s=15.0)
        print(json.dumps(res or {'ok': False, 'error': 'timeout', 'req': rid}, indent=2))
    elif args.cmd == 'frontmost':
        print(query_frontmost(serial, args.pids).rstrip())
    elif args.cmd == 'stderr-progs':
        if args.clear or not args.programs:
            subprocess.run(['adb', '-s', serial, 'shell', f'run-as {PACKAGE} rm -f {DATA_REL}/tmp/ios27-stderr-progs'],
                           check=True, timeout=10)
            print('Cleared ios27-stderr-progs')
        else:
            subprocess.run(
                ['adb', '-s', serial, 'shell', '-T',
                 f'run-as {PACKAGE} sh -c "mkdir -p {DATA_REL}/tmp && cat > {DATA_REL}/tmp/ios27-stderr-progs"'],
                input=(args.programs.strip() + '\n').encode('utf-8'), check=True, timeout=10,
            )
            print(f'Set ios27-stderr-progs={args.programs.strip()}')
    elif args.cmd == 'screenshot':
        sz, seq = capture_png(serial, args.output, auto_orient=args.orient)
        print(f'Saved {args.output} ({sz} B, seq={seq})')
    elif args.cmd == 'button':
        if args.name in ('appswitcher', 'shake'):
            send_hid(serial, [args.name])
        else:
            btn = 'side' if args.name == 'lock' else args.name
            send_hid(serial, [f'button {btn} down'])
            time.sleep(0.08)
            send_hid(serial, [f'button {btn} up'])
        print(f'Sent button/action: {args.name}')
    elif args.cmd == 'rotate':
        send_hid(serial, [f'rotate {args.direction}'])
        print(f'Rotated: {args.direction}')
    elif args.cmd == 'orientation':
        if not args.value:
            print(read_orientation(serial))
        else:
            send_hid(serial, [f'orientation {args.value}'])
            print(f'Orientation: {args.value}')
    elif args.cmd == 'biometric':
        send_hid(serial, [f'biometric {args.action}'])
        print(f'Biometric: {args.action}')
    elif args.cmd == 'tap':
        tx, ty = unrotate_point(args.x, args.y, read_orientation(serial)) if args.orient else (args.x, args.y)
        send_hid(serial, [f'touch down {tx:.6f} {ty:.6f} none'])
        time.sleep(0.08)
        send_hid(serial, [f'touch up {tx:.6f} {ty:.6f} none'])
        print(f'Tapped ({tx:.4f}, {ty:.4f})')
    elif args.cmd == 'swipe':
        if args.orient:
            orient = read_orientation(serial)
            x1, y1 = unrotate_point(args.x1, args.y1, orient)
            x2, y2 = unrotate_point(args.x2, args.y2, orient)
        else:
            x1, y1, x2, y2 = args.x1, args.y1, args.x2, args.y2
        send_swipe(serial, x1, y1, x2, y2,
                   steps=args.steps, duration_ms=args.duration, edge=args.edge)
        print(f'Swiped ({x1:.3f},{y1:.3f}) -> ({x2:.3f},{y2:.3f}) edge={args.edge}')
    elif args.cmd == 'gesture':
        x1, y1, x2, y2, edge, steps = NAMED_GESTURES[args.name]
        send_swipe(serial, x1, y1, x2, y2, steps=steps, edge=edge)
        print(f'Performed gesture: {args.name}')
    elif args.cmd == 'sync-network':
        from ios27_network import android_link
        dump = subprocess.check_output(['adb', '-s', serial, 'shell', 'dumpsys', 'connectivity'],
                                       text=True, encoding='utf-8', errors='replace', timeout=15)
        keys = android_link(dump)
        print(json.dumps(keys, indent=2))
    elif args.cmd == 'type':
        send_text(serial, args.text, submit=args.submit)
        print(f'Typed {len(args.text)} char(s)' + (' + Return' if args.submit else ''))
    elif args.cmd == 'stats':
        s = sample_device(serial, session='ctl')
        if not s:
            raise SystemExit(f'Could not sample {serial}')
        update_index(tdir, latest=s)
        print(json.dumps(s, indent=2))


if __name__ == '__main__':
    main()
