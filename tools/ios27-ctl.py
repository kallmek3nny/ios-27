"""simctl-style CLI controller for a running native iOS 27 session on Android.

Talks to the staged Galaxy host via ADB:
- openurl <url>           Open a URL in Safari or its registered iOS app
- launch <bundle-id>      Launch any installed iOS app via FrontBoard
- location <lat> <lon>    Simulate GPS coordinates (requires locationd / --full)
- screenshot <path.png>   Capture the current 1206x2622 iOS framebuffer as PNG
- button <name>           Press home | volup | voldown | lock
- tap <x> <y>             Tap normalized coordinates (0.0..1.0)
- type <text> [--submit]  Send UTF-8 text (and optional Return) via textinput.sock
- stats [--report]        Show live Galaxy S25+ battery/CPU stats or session index
"""

from __future__ import annotations

import argparse
import base64
import json
from pathlib import Path
import secrets
import struct
import subprocess
import sys
import time
import zlib

TOOLS = Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
from ios27_device import KIT, select_device
from ios27_telemetry import sample_device, update_index

PACKAGE = 'org.ios27.host'
DATA_REL = 'files/ios27-device-ui/data'


def send_hid(serial: str, lines: list[str]) -> None:
    payload = ''.join(l + '\n' for l in lines).encode('utf-8')
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} files/darling/bin/simhid-send {DATA_REL}/simhid.sock'],
        input=payload, check=True, timeout=10,
    )


def send_openurl_line(serial: str, line: str) -> None:
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} sh -c "mkdir -p {DATA_REL}/tmp && cat > {DATA_REL}/tmp/x86sim-openurl"'],
        input=(line + '\n').encode('utf-8'), check=True, timeout=10,
    )


def send_openurl_req(serial: str, payload: dict) -> str:
    rid = secrets.token_hex(4)
    send_openurl_line(serial, f'req {rid} {json.dumps(payload, separators=(",", ":"))}')
    return rid


def capture_png(serial: str, out_path: Path) -> tuple[int, int]:
    raw = subprocess.check_output(
        ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'cat', f'{DATA_REL}/framebuffer.bgra'],
        timeout=20,
    )
    if len(raw) < 16:
        raise RuntimeError('framebuffer.bgra too small or missing')
    w, h, stride, seq = struct.unpack_from('<IIII', raw, 0)
    if w == 0 or h == 0 or len(raw) < 16 + stride * h:
        raise RuntimeError(f'invalid framebuffer header {w}x{h} stride={stride} seq={seq}')
    mv = memoryview(raw)[16:]
    rows = []
    for y in range(h):
        row = mv[y * stride : y * stride + w * 4]
        rgb = bytearray(w * 3)
        rgb[0::3] = row[2::4]
        rgb[1::3] = row[1::4]
        rgb[2::3] = row[0::4]
        rows.append(b'\x00' + bytes(rgb))
    idat = zlib.compress(b''.join(rows), 3)

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', idat) + chunk(b'IEND', b'')
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(png)
    return len(png), seq


def send_text(serial: str, text: str, *, submit: bool = False) -> None:
    b64 = base64.b64encode(text.encode('utf-8')).decode('ascii')
    payload = f'+{b64}\n' + ('r\n' if submit else '')
    subprocess.run(
        ['adb', '-s', serial, 'shell', '-T',
         f'run-as {PACKAGE} files/darling/bin/simhid-send {DATA_REL}/textinput.sock'],
        input=payload, text=True, check=True, timeout=10,
    )


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', help='ADB device serial')
    parser.add_argument('--kit', type=Path, default=KIT)
    sub = parser.add_subparsers(dest='cmd', required=True)

    p_url = sub.add_parser('openurl', help='open a URL in Safari or its handler app')
    p_url.add_argument('url')

    p_app = sub.add_parser('launch', help='launch an iOS app by bundle identifier')
    p_app.add_argument('bundle_id')

    p_loc = sub.add_parser('location', help='simulate GPS coordinates (lat lon) or --clear')
    p_loc.add_argument('lat', type=float, nargs='?')
    p_loc.add_argument('lon', type=float, nargs='?')
    p_loc.add_argument('--clear', action='store_true')

    p_shot = sub.add_parser('screenshot', help='capture current iOS framebuffer to PNG')
    p_shot.add_argument('output', type=Path)

    p_btn = sub.add_parser('button', help='press a hardware button')
    p_btn.add_argument('name', choices=('home', 'volup', 'voldown', 'lock'))

    p_tap = sub.add_parser('tap', help='tap normalized coordinates (0.0..1.0)')
    p_tap.add_argument('x', type=float)
    p_tap.add_argument('y', type=float)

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
        send_openurl_line(serial, f'app {args.bundle_id}')
        print(f'Launched app: {args.bundle_id}')
    elif args.cmd == 'location':
        if args.clear:
            rid = send_openurl_req(serial, {'cmd': 'location', 'clear': True})
            print(f'Cleared simulated location (req {rid})')
        else:
            if args.lat is None or args.lon is None:
                parser.error('specify lat lon or --clear')
            rid = send_openurl_req(serial, {'cmd': 'location', 'lat': args.lat, 'lon': args.lon})
            print(f'Set simulated location {args.lat}, {args.lon} (req {rid})')
    elif args.cmd == 'screenshot':
        sz, seq = capture_png(serial, args.output)
        print(f'Saved {args.output} ({sz} B, seq={seq})')
    elif args.cmd == 'button':
        send_hid(serial, [f'button {args.name} down'])
        time.sleep(0.08)
        send_hid(serial, [f'button {args.name} up'])
        print(f'Pressed button: {args.name}')
    elif args.cmd == 'tap':
        send_hid(serial, [f'touch down {args.x:.6f} {args.y:.6f} none'])
        time.sleep(0.08)
        send_hid(serial, [f'touch up {args.x:.6f} {args.y:.6f} none'])
        print(f'Tapped ({args.x:.4f}, {args.y:.4f})')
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
