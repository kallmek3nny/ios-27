"""Common locations and ADB device selection for the native simulator tools."""
from pathlib import Path
import subprocess

KIT = Path(__file__).resolve().parents[1] / 'out/native-runtime-2026-11-15'


def select_device(serial=None):
    adb = ['adb'] + (['-s', serial] if serial else [])
    # Resolve Android's default just once to keep all subprocesses on the same phone.
    result = subprocess.run([*adb, 'get-serialno'], capture_output=True, text=True, timeout=15)
    device = result.stdout.strip()
    if result.returncode or not device or device == 'unknown':
        raise SystemExit(result.stderr.strip() or 'Connect the staged Galaxy or select it with --serial')
    return device
