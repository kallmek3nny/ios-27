"""Install a hash-checked original test in the private runtime's guest view."""
from pathlib import Path
import argparse
import base64
import hashlib
import json
import re
import shlex
import subprocess

from ios27_device import KIT, select_device

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--kit', type=Path, default=KIT)
parser.add_argument('--serial')
parser.add_argument('name')
parser.add_argument('--device-name')
args = parser.parse_args()
root = args.kit.resolve()
device_name = args.device_name or args.name
if not all(re.fullmatch(r'[a-z0-9-]+', n) for n in (args.name, device_name)):
    parser.error('invalid probe name')
record = json.loads((root / (args.name + '-build.json')).read_text())
data = (root / args.name).read_bytes()
if hashlib.sha256(data).hexdigest() != record['sha256']:
    raise ValueError('Probe does not match the build record')
base = '/data/user/0/org.ios27.host/files/darling'
relative = '/usr/libexec/ios27-' + device_name
destination = base + '/libexec/darling' + relative
adb = ['adb', '-s', select_device(args.serial), 'shell']
existing = subprocess.run([*adb, 'run-as', 'org.ios27.host', 'sha256sum', destination],
                          capture_output=True, text=True, timeout=30)
if existing.returncode == 0:
    if existing.stdout.split()[0] != record['sha256']:
        raise ValueError('Existing device file differs, select a new --device-name')
else:
    command = 'run-as org.ios27.host sh -c ' + shlex.quote('set -C\nbase64 -d > ' + destination)
    subprocess.run([*adb, '-T', command], input=base64.b64encode(data), check=True, timeout=60)
    actual = subprocess.check_output([*adb, 'run-as', 'org.ios27.host', 'sha256sum', destination],
                                     text=True, timeout=30).split()[0]
    if actual != record['sha256']:
        raise ValueError('Staged probe checksum mismatch')
    subprocess.run([*adb, 'run-as', 'org.ios27.host', 'chmod', '755', destination], check=True, timeout=30)
record.update(device_path=destination, guest_path=relative, foreground_used=False)
output = root / (device_name + '-device.json')
if not output.exists() or json.loads(output.read_bytes()) != record:
    with output.open('x') as stream:
        json.dump(record, stream, indent=2)
        stream.write('\n')
print(json.dumps(record, indent=2))
