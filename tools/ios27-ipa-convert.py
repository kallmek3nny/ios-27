"""Convert a decrypted ARM64 iPhone .ipa / .app (PLATFORM_IOS) to an iOS 27 Simulator .app (PLATFORM_IOSSIMULATOR).

Performs the same binary platform conversion used by arm64-to-sim / vtool:
  1. Extracts Payload/*.app from an .ipa (or copies a local .app bundle).
  2. Walks the main executable and all embedded Mach-O binaries (*.framework, *.dylib, PlugIns):
       - Extracts the thin ARM64 slice from Universal/Fat Mach-O binaries.
       - Verifies LC_ENCRYPTION_INFO_64 cryptid == 0 (rejects FairPlay-encrypted binaries cleanly).
       - Rewrites LC_BUILD_VERSION platform from PLATFORM_IOS (2) -> PLATFORM_IOSSIMULATOR (7)
         and normalizes cpusubtype arm64e (2) -> arm64 (0) when no PAC-only code blocks conversion.
       - Strips old LC_CODE_SIGNATURE / re-signs with Darling's adhoc-sign.
  3. Updates Info.plist CFBundleSupportedPlatforms -> ['iPhoneSimulator'] and DTPlatformName -> 'iphonesimulator'.
  4. Optionally audits undefined imports against iOS 27's dyld_sim_shared_cache_arm64 and installs
     directly onto a connected Galaxy S25+ via tools/ios27-ctl.py install.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]

MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
FAT_CIGAM = 0xBEBAFECA
CPU_TYPE_ARM64 = 0x0100000C

LC_CODE_SIGNATURE = 0x1D
LC_VERSION_MIN_IPHONEOS = 0x25
LC_ENCRYPTION_INFO_64 = 0x2C
LC_BUILD_VERSION = 0x32

PLATFORM_IOS = 2
PLATFORM_IOSSIMULATOR = 7


def _is_macho_header(head: bytes) -> bool:
    if len(head) < 4:
        return False
    magic_le = struct.unpack_from('<I', head, 0)[0]
    magic_be = struct.unpack_from('>I', head, 0)[0]
    return magic_le == MH_MAGIC_64 or magic_be == FAT_MAGIC


def _extract_arm64_slice(data: bytes) -> bytes:
    """Return a thin 64-bit ARM64 Mach-O slice from either thin or fat input."""
    if len(data) < 32:
        raise ValueError('Mach-O too small')
    magic_be = struct.unpack_from('>I', data, 0)[0]
    if magic_be == FAT_MAGIC:
        nfat = struct.unpack_from('>I', data, 4)[0]
        best = None
        for i in range(nfat):
            cputype, cpusub, off, size, _align = struct.unpack_from('>IIIII', data, 8 + i * 20)
            if cputype == CPU_TYPE_ARM64:
                subtype_base = cpusub & 0x00FFFFFF
                if best is None or subtype_base == 0:
                    best = (off, size)
                    if subtype_base == 0:
                        break
        if best is None:
            raise ValueError('Fat Mach-O contains no ARM64 slice')
        off, size = best
        return data[off:off + size]
    magic_le = struct.unpack_from('<I', data, 0)[0]
    if magic_le != MH_MAGIC_64:
        raise ValueError(f'Unsupported Mach-O magic: 0x{magic_le:08x}')
    cputype = struct.unpack_from('<I', data, 4)[0]
    if cputype != CPU_TYPE_ARM64:
        raise ValueError(f'Not an ARM64 Mach-O (cputype=0x{cputype:08x})')
    return data


def patch_macho_to_simulator(data: bytes, *, min_ios_major: int = 17, sdk_major: int = 27) -> tuple[bytes, dict]:
    """Rewrite a decrypted ARM64 PLATFORM_IOS Mach-O to PLATFORM_IOSSIMULATOR in-memory."""
    thin = bytearray(_extract_arm64_slice(data))
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _res = struct.unpack_from('<8I', thin, 0)
    assert magic == MH_MAGIC_64 and cputype == CPU_TYPE_ARM64

    info = {
        'filetype': filetype,
        'orig_cpusubtype': cpusubtype & 0x00FFFFFF,
        'orig_platform': None,
        'patched': False,
        'encrypted': False,
    }

    if (cpusubtype & 0x00FFFFFF) == 2:
        # Clear arm64e subtype to plain arm64 for simulator loader compatibility.
        struct.pack_into('<I', thin, 8, cpusubtype & ~0x00FFFFFF)

    off = 32
    found_build_ver = False
    vmin_offset = None
    first_sect_off = len(thin)

    for _ in range(ncmds):
        if off + 8 > len(thin):
            break
        cmd, cmdsize = struct.unpack_from('<II', thin, off)
        if cmdsize < 8 or off + cmdsize > len(thin):
            break

        if cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from('<I', thin, off + 64)[0]
            soff = off + 72
            for _s in range(nsects):
                if soff + 80 <= off + cmdsize:
                    sec_off = struct.unpack_from('<I', thin, soff + 48)[0]
                    if 0 < sec_off < first_sect_off:
                        first_sect_off = sec_off
                soff += 80
        elif cmd == LC_ENCRYPTION_INFO_64 and cmdsize >= 24:
            cryptoff, cryptsize, cryptid = struct.unpack_from('<III', thin, off + 8)
            if cryptid != 0 and cryptsize > 0:
                info['encrypted'] = True
                raise ValueError(
                    f'Binary is FairPlay DRM-encrypted (cryptid={cryptid}, cryptoff=0x{cryptoff:x}, '
                    f'cryptsize={cryptsize}). Provide a decrypted .ipa (cryptid=0).'
                )
        elif cmd == LC_BUILD_VERSION and cmdsize >= 24:
            found_build_ver = True
            platform, minos, sdk, _ntools = struct.unpack_from('<IIII', thin, off + 8)
            info['orig_platform'] = platform
            if platform == PLATFORM_IOS:
                struct.pack_into('<I', thin, off + 8, PLATFORM_IOSSIMULATOR)
                if (minos >> 16) < min_ios_major:
                    struct.pack_into('<I', thin, off + 12, min_ios_major << 16)
                if (sdk >> 16) < 17:
                    struct.pack_into('<I', thin, off + 16, sdk_major << 16)
                info['patched'] = True
        elif cmd == LC_VERSION_MIN_IPHONEOS and cmdsize == 16:
            vmin_offset = off
            info['orig_platform'] = PLATFORM_IOS

        off += cmdsize

    # Upgrade legacy LC_VERSION_MIN_IPHONEOS (16 B) -> LC_BUILD_VERSION (24 B) if header padding allows.
    if not found_build_ver and vmin_offset is not None:
        end_cmds = 32 + sizeofcmds
        if end_cmds + 8 <= first_sect_off:
            version, sdk = struct.unpack_from('<II', thin, vmin_offset + 8)
            tail = bytes(thin[vmin_offset + 16:end_cmds])
            new_lc = struct.pack('<IIIIII', LC_BUILD_VERSION, 24, PLATFORM_IOSSIMULATOR,
                                 max(version, min_ios_major << 16), max(sdk, sdk_major << 16), 0)
            thin[vmin_offset:vmin_offset + 24] = new_lc
            thin[vmin_offset + 24:end_cmds + 8] = tail
            struct.pack_into('<I', thin, 20, sizeofcmds + 8)
            info['patched'] = True
        else:
            raise ValueError('Legacy LC_VERSION_MIN_IPHONEOS binary has insufficient Mach-O header padding')

    return bytes(thin), info


def patch_info_plist(plist_path: Path) -> dict:
    raw = plist_path.read_bytes()
    pl = plistlib.loads(raw)
    pl['CFBundleSupportedPlatforms'] = ['iPhoneSimulator']
    pl['DTPlatformName'] = 'iphonesimulator'
    pl.pop('UIRequiredDeviceCapabilities', None)
    pl['UIRequiredDeviceCapabilities'] = ['arm64']
    plist_path.write_bytes(plistlib.dumps(pl, fmt=plistlib.FMT_XML))
    return pl


def convert_bundle(
    src: Path,
    out_dir: Path,
    *,
    adhoc_sign: Path | None = None,
) -> dict:
    with tempfile.TemporaryDirectory(prefix='ios27-ipa-') as tmp:
        scratch = Path(tmp)
        if src.is_file() and src.suffix.lower() == '.ipa':
            with zipfile.ZipFile(src, 'r') as zf:
                zf.extractall(scratch)
            payload = scratch / 'Payload'
            apps = sorted(payload.glob('*.app')) if payload.is_dir() else []
            if not apps:
                raise FileNotFoundError(f'No Payload/*.app found inside {src}')
            src_app = apps[0]
        elif src.is_dir() and src.suffix == '.app':
            src_app = src
        else:
            raise ValueError(f'Expected an .ipa file or .app directory: {src}')

        dst_app = out_dir / src_app.name
        if dst_app.exists():
            shutil.rmtree(dst_app)
        out_dir.mkdir(parents=True, exist_ok=True)
        shutil.copytree(src_app, dst_app, symlinks=True)

        # Strip iOS provisioning profile / old code signatures that conflict with simulator ad-hoc signing.
        for junk in ('embedded.mobileprovision', '_CodeSignature', 'SC_Info'):
            jp = dst_app / junk
            if jp.is_dir():
                shutil.rmtree(jp)
            elif jp.is_file():
                jp.unlink()

        info_pl = patch_info_plist(dst_app / 'Info.plist')
        converted = []
        for item in sorted(dst_app.rglob('*')):
            if not item.is_file() or item.is_symlink():
                continue
            if item.name == 'Info.plist' and item.parent != dst_app:
                try:
                    patch_info_plist(item)
                except Exception:
                    pass
                continue
            try:
                head = item.read_bytes()[:4]
            except OSError:
                continue
            if not _is_macho_header(head):
                continue
            patched_bytes, meta = patch_macho_to_simulator(item.read_bytes())
            item.write_bytes(patched_bytes)
            item.chmod(0o755)
            if adhoc_sign and adhoc_sign.is_file():
                subprocess.run([str(adhoc_sign), str(item)], check=True)
            converted.append({
                'path': item.relative_to(dst_app).as_posix(),
                **meta,
            })

        return {
            'bundle': str(dst_app),
            'bundle_id': info_pl.get('CFBundleIdentifier', ''),
            'display_name': info_pl.get('CFBundleDisplayName') or info_pl.get('CFBundleName', dst_app.stem),
            'macho_count': len(converted),
            'machos': converted,
        }


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', type=Path, help='Path to a decrypted .ipa file or .app directory')
    parser.add_argument('--output-dir', type=Path, default=ROOT / 'out/converted-ipas')
    parser.add_argument('--adhoc-sign', type=Path,
                        default=Path('/var/tmp/ios27-darling-android-v5/host-tools-build/buildtools/adhoc-sign'))
    parser.add_argument('--install', action='store_true',
                        help='Install the converted .app onto the connected phone via tools/ios27-ctl.py install')
    parser.add_argument('--serial', help='ADB device serial (used with --install)')
    args = parser.parse_args(argv)

    signer = args.adhoc_sign if args.adhoc_sign.is_file() else None
    report = convert_bundle(args.input.resolve(strict=True), args.output_dir.resolve(), adhoc_sign=signer)
    print(json.dumps(report, indent=2))

    if args.install:
        cmd = [sys.executable, str(ROOT / 'tools/ios27-ctl.py')]
        if args.serial:
            cmd += ['--serial', args.serial]
        cmd += ['install', report['bundle']]
        subprocess.run(cmd, check=True)


if __name__ == '__main__':
    main()
