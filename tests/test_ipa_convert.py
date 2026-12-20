"""Unit tests for tools/ios27-ipa-convert.py (PLATFORM_IOS -> PLATFORM_IOSSIMULATOR conversion)."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('ios27_ipa_convert', ROOT / 'tools' / 'ios27-ipa-convert.py')
MOD = importlib.util.module_from_spec(SPEC)
sys.modules['ios27_ipa_convert'] = MOD
SPEC.loader.exec_module(MOD)


def _make_macho_with_cmds(cmds: bytes, ncmds: int, *, cpusubtype: int = 0, pad: int = 64) -> bytes:
    header = struct.pack('<8I', MOD.MH_MAGIC_64, MOD.CPU_TYPE_ARM64, cpusubtype, 2, ncmds, len(cmds), 0, 0)
    return header + cmds + (b'\x00' * pad)


class TestIpaConvert(unittest.TestCase):
    def test_rewrites_platform_ios_to_simulator(self):
        lc = struct.pack('<6I', MOD.LC_BUILD_VERSION, 24, MOD.PLATFORM_IOS, 16 << 16, 17 << 16, 0)
        raw = _make_macho_with_cmds(lc, 1, cpusubtype=2)
        patched, meta = MOD.patch_macho_to_simulator(raw)
        self.assertTrue(meta['patched'])
        self.assertEqual(meta['orig_platform'], MOD.PLATFORM_IOS)
        self.assertEqual(struct.unpack_from('<I', patched, 8)[0], 0)
        cmd, cmdsize, plat, minos, sdk, _ = struct.unpack_from('<6I', patched, 32)
        self.assertEqual((cmd, cmdsize, plat), (MOD.LC_BUILD_VERSION, 24, MOD.PLATFORM_IOSSIMULATOR))
        self.assertGreaterEqual(minos >> 16, 17)
        self.assertGreaterEqual(sdk >> 16, 17)

    def test_upgrades_legacy_version_min_iphoneos(self):
        lc = struct.pack('<4I', MOD.LC_VERSION_MIN_IPHONEOS, 16, 12 << 16, 14 << 16)
        raw = _make_macho_with_cmds(lc, 1, pad=64)
        patched, meta = MOD.patch_macho_to_simulator(raw)
        self.assertTrue(meta['patched'])
        cmd, cmdsize, plat = struct.unpack_from('<3I', patched, 32)
        self.assertEqual((cmd, cmdsize, plat), (MOD.LC_BUILD_VERSION, 24, MOD.PLATFORM_IOSSIMULATOR))
        self.assertEqual(struct.unpack_from('<I', patched, 20)[0], 24)

    def test_rejects_fairplay_encrypted_binary(self):
        lc_enc = struct.pack('<6I', MOD.LC_ENCRYPTION_INFO_64, 24, 0x4000, 0x8000, 1, 0)
        lc_bv = struct.pack('<6I', MOD.LC_BUILD_VERSION, 24, MOD.PLATFORM_IOS, 17 << 16, 17 << 16, 0)
        raw = _make_macho_with_cmds(lc_enc + lc_bv, 2)
        with self.assertRaisesRegex(ValueError, 'FairPlay DRM-encrypted'):
            MOD.patch_macho_to_simulator(raw)

    def test_extracts_arm64_slice_from_fat_binary(self):
        lc = struct.pack('<6I', MOD.LC_BUILD_VERSION, 24, MOD.PLATFORM_IOS, 17 << 16, 17 << 16, 0)
        thin = _make_macho_with_cmds(lc, 1)
        off = 4096
        fat_hdr = struct.pack('>II', MOD.FAT_MAGIC, 1)
        fat_arch = struct.pack('>IIIII', MOD.CPU_TYPE_ARM64, 0, off, len(thin), 14)
        fat = fat_hdr + fat_arch + b'\x00' * (off - len(fat_hdr) - len(fat_arch)) + thin
        patched, meta = MOD.patch_macho_to_simulator(fat)
        self.assertTrue(meta['patched'])
        self.assertEqual(struct.unpack_from('<I', patched, 0)[0], MOD.MH_MAGIC_64)


if __name__ == '__main__':
    unittest.main()
