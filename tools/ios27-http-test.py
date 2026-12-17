"""Exercise the staged iOS simulator's TCP client against a private loopback HTTP fixture."""
import argparse
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import secrets
import subprocess
import sys
import threading

from ios27_device import KIT, select_device


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', type=Path, default=KIT)
    parser.add_argument('--serial')
    args = parser.parse_args()
    kit = args.kit.resolve()
    test = json.loads((kit / 'guest-http-simulator-device.json').read_bytes())
    marker = secrets.token_hex(16)
    served = threading.Event()

    class Fixture(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != '/ios27':
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Length', str(len(marker)))
            self.end_headers()
            self.wfile.write(marker.encode('ascii'))
            served.set()

    serial = select_device(args.serial)
    adb = ['adb', '-s', serial, 'reverse']
    with HTTPServer(('127.0.0.1', 0), Fixture) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        subprocess.run([*adb, '--no-rebind', 'tcp:42827', f'tcp:{server.server_port}'], check=True, timeout=10)
        try:
            subprocess.run([sys.executable, Path(__file__).with_name('ios27-boot.py'), '--kit', kit,
                            '--serial', serial, '--seconds', '20',
                            '--test-program', test['guest_path'], '--test-marker', 'DARWIN_HTTP_OK',
                            '--sim-env', 'IOS27_HTTP_MARKER=' + marker, '--dserver-log-level', 'error'],
                           check=True, timeout=95)
            if not served.is_set():
                raise RuntimeError('The guest did not reach this HTTP fixture')
        finally:
            server.shutdown()
            subprocess.run([*adb, '--remove', 'tcp:42827'], check=True, timeout=10)


if __name__ == '__main__':
    main()
