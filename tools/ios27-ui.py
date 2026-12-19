"""Launch the interactive ARM64 simulator on the staged Galaxy using the local runtime kit."""

import argparse
from pathlib import Path
import runpy
import sys


TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from ios27_device import KIT, select_device
SERVICES = (
    'com.apple.diagnosticd', 'com.apple.cfprefsd.xpc.daemon',
    'com.apple.cfprefsd.xpc.daemon.system', 'com.apple.distnoted.xpc.daemon',
    'com.apple.containermanagerd.system', 'com.apple.containermanagerd',
    'com.apple.mobile.installd', 'com.apple.lsd', 'com.apple.iconservices.iconservicesagent',
    'com.apple.pluginkit.pkd', 'com.apple.systemstatusd',
)
APP_SERVICES = (
    'com.apple.calaccessd', 'com.apple.TextInput.kbd', 'com.apple.splashboardd',
    'com.apple.pasteboard.pasted', 'com.apple.Safari.History',
)
APP_ANGELS = ('com.apple.InputUI', 'com.apple.UIKit.OverlayUI')
# The updater owns the com.apple.spotlightknowledged Mach service on 24A434.
SEARCH_SERVICES = ('com.apple.searchd', 'com.apple.corespotlightservice', 'com.apple.spotlightknowledged.updater')
SYSTEM_SERVICES = (
    'com.apple.chronod', 'com.apple.replicatord', 'com.apple.liveactivitiesd',
    'com.apple.biomed', 'com.apple.FileCoordination',
    'com.apple.contactsd', 'com.apple.assetsd', 'com.apple.FileProvider',
    'com.apple.DesktopServicesHelper', 'com.apple.assistant_cdmd', 'com.apple.usernotificationsd',
    'com.apple.tccd', 'com.apple.mobilegestalt.xpc', 'com.apple.fontservicesd',
    'com.apple.geod', 'com.apple.navd', 'com.apple.Maps.mapssyncd', 'com.apple.nanoregistryd',
    'com.apple.remindd', 'com.apple.medialibraryd', 'com.apple.donotdisturbd', 'com.apple.mediaremoted',
)
SYSTEM_ANGELS = ('com.apple.PosterBoard', 'com.apple.PhotosViewService')
FULL_EXTRA_SERVICES = (
    'com.apple.installcoordinationd', 'com.apple.mobiletimerd', 'com.apple.locationd',
    'com.apple.financed', 'com.apple.passd', 'com.apple.finhealthd', 'com.apple.healthd', 'com.apple.healthappd',
    'com.apple.StatusKitAgent', 'com.apple.sharingd',
    'com.apple.CoreAuthentication.daemon', 'com.apple.storekitd', 'com.apple.quicklook.ThumbnailsAgent',
    'com.apple.midiserver-sim', 'com.apple.wcd', 'com.apple.voiced',
    'com.apple.GameController.gamecontrollerd', 'com.apple.PointerUI.pointeruid', 'com.apple.DragUI.druid',
    # Exclude com.apple.syncdefaultsd on iOS (matches x86Sim iOS UI): its EndToEndEncryptionAllPlatforms
    # store traps with SIGTRAP ("Should not lazily create sync manager") and stalls Preview on com.apple.kvsd.
    'com.apple.nanotimekitcompaniond', 'com.apple.accountsd', 'com.apple.ctkd',
)
FULL_EXTRA_ANGELS = ('com.apple.sharinguiservice', 'com.apple.LocalAuthenticationUIService')
# Siri / MobileAsset / TTS download daemons (~870 MB UAF speech models + SiriAUSP/MauiAUSP/MacinTalkAUSP).
# Opt-in via --siri so --full stays within Android's LMKD memory budget on 12 GB phones.
SIRI_SERVICES = (
    'com.apple.assistantd', 'com.apple.mobileassetd', 'com.apple.assetsubscriptiond',
    'com.apple.corespeechd', 'com.apple.sirittsd', 'com.apple.siriinferenced',
    'com.apple.siriknowledged', 'com.apple.siriactionsd', 'com.apple.accessibility.axassetsd',
)
SIRI_ANGELS = ('com.apple.campo',)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', type=Path, default=KIT, help='prepared native-runtime directory')
    parser.add_argument('--serial', help='select the staged Android device')
    parser.add_argument('--seconds', type=int, default=1800, help='session duration, default 30 minutes')
    parser.add_argument('--apps', action='store_true', help='enable the 24-job Calendar and Safari profile')
    parser.add_argument('--text-input', action='store_true', help='enable the experimental 25-job profile with the Android keyboard')
    parser.add_argument('--search', action='store_true', help='enable text input and the three experimental Spotlight jobs (28 jobs total)')
    parser.add_argument('--system', action='store_true', help='extend --search with widget, wallpaper, file, contacts and photo services')
    parser.add_argument('--network', action='store_true', help='mirror the Android link at boot and resolve hostnames through Android')
    parser.add_argument('--audio', action='store_true', help='enable experimental simulator playback in the Android preview')
    parser.add_argument('--metal', action='store_true', help='enable Metal GPU rendering via mtlvk on Android Vulkan')
    parser.add_argument('--simshim', action='store_true', help='inject libsimshim.dylib for sandbox/power/Metal/FileProvider interposing')
    parser.add_argument('--openurl', action='store_true', help='enable in-guest openurl helper for URL/app launching via data/tmp/x86sim-openurl')
    parser.add_argument('--fpsim2host', action='store_true', help='enable FileProvider sim2host helper for Files app')
    parser.add_argument('--full', action='store_true', help='enable the full native iOS 27 stack (Metal GPU, network, audio, keyboard, all system services)')
    parser.add_argument('--siri', action='store_true', help='also enable Siri/TTS/MobileAsset daemons (heavier RAM/asset downloads)')
    parser.add_argument('--trace', action='store_true', help='capture native app faults')
    parser.add_argument('--snapshot-seconds', type=int, help='capture a guest thread snapshot at this time, implies --trace')
    parser.add_argument('--fps', type=int, help='display pacing rate in Hz (SIMFB_HZ; default 30 headless, 60 interactive)')
    parser.add_argument('--headless', action='store_true', help='leave Android in the background')
    parser.add_argument('--recover', metavar='SESSION', help='restore files from an interrupted session and exit')
    args = parser.parse_args()
    kit = args.kit.resolve()
    runner = TOOLS / 'ios27-transport.py'
    if not (kit / 'simulator-device-ui.json').is_file():
        parser.error(f'local runtime kit missing at {kit}')
    if not 5 <= args.seconds <= 86400:
        parser.error('--seconds must be between 5 and 86400')
    if args.snapshot_seconds is not None and not 1 <= args.snapshot_seconds < args.seconds:
        parser.error('--snapshot-seconds must be positive and precede the deadline')
    if args.recover:
        options = ['--recover', args.recover]
    else:
        if args.full:
            args.system = True
            args.network = True
            args.metal = True
            args.simshim = True
            if all((kit / name).is_file() for name in ('ios27-audio.dylib', 'ios27-audio.dylib.json')):
                args.audio = True
        search = args.search or args.system
        text_input = args.text_input or search
        apps = args.apps or text_input
        services = SERVICES + APP_SERVICES if apps else SERVICES
        angels = APP_ANGELS if apps else ()
        if search:
            services += SEARCH_SERVICES
        if text_input:
            # SpringBoard otherwise retries com.apple.sleepd.sleepserver throughout editing.
            services += ('com.apple.sleepd',)
        if args.system:
            services += SYSTEM_SERVICES
            angels += SYSTEM_ANGELS
        if args.full:
            services += FULL_EXTRA_SERVICES
            angels += FULL_EXTRA_ANGELS
        if args.siri:
            services += SIRI_SERVICES
            angels += SIRI_ANGELS
        if args.network:
            for name in ('guest-network-store-simulator', 'guest-network-store-simulator-build.json',
                         'guest-network-start-build.json', 'android-simulator-dns', 'android-simulator-dns.json'):
                if not (kit / name).is_file():
                    parser.error(f'network helper missing from {kit}: {name}')
            services += ('com.apple.configd_sim', 'com.apple.cfnetwork.cfnetworkagent',
                         'com.apple.nsurlsessiond', 'com.apple.webprivacyd', 'com.apple.trustd',
                         'com.apple.securityd', 'com.apple.cloudd', 'com.apple.browserkitd',
                         'com.apple.SafariBookmarksSyncAgent')
        options = [
            'got-check', '--iokitsimd', '--iokitsimd-launcher=ios27-iokit-service',
            '--drain-syslog', '--nonblocking-syslog',
            '--bb-uisensor', '--universal-iosurface', '--dserver-log-level=error',
            '--dserver-log-bytes=65536', f'--seconds={args.seconds}',
            '--extra-daemons=' + ','.join(services),
        ]
        if not (args.simshim or args.metal):
            # Without simshim's os_state_add_handler dummy handle, PaperBoardUI needs os_activity enabled.
            options.append('--enable-os-activity')
        fps = args.fps if args.fps is not None else (30 if args.headless else 60)
        if not 0 <= fps <= 120:
            parser.error('--fps must be between 0 and 120')
        options.append(f'--fps={fps}')
        if angels:
            options.append('--launch-angels=' + ','.join(angels))
        if args.metal:
            options.append('--metal')
        if args.simshim:
            options.append('--simshim')
        if args.fpsim2host or args.full:
            options.append('--fpsim2host')
        if args.openurl or args.full:
            options.append('--openurl')
        if args.full:
            options.append('--on-demand-extra')
        if args.system and (kit / 'guest-runtime-paths-device.json').is_file():
            options.append('--runtime-paths')
        if (kit / 'guest-control-catalog.dylib-build.json').is_file():
            # A boot without the simulator catalog would discard saved controls.
            options.append('--control-catalog')
        if args.network:
            options.append('--network')
        if args.audio:
            if not all((kit / name).is_file() for name in ('ios27-audio.dylib', 'ios27-audio.dylib.json')):
                parser.error('build ios27-audio.dylib with tools/build-ios27-audio.py first')
            options.append('--audio')
        if text_input:
            helper = kit / 'ios27-text-input.dylib'
            if not helper.is_file() or not helper.with_suffix('.dylib.sha256').is_file():
                parser.error('build ios27-text-input.dylib first with tools/build-ios27-text-input.py')
            options.append('--text-input')
        if not args.headless:
            options.append('--preview-on-frame')
        if args.trace or args.snapshot_seconds:
            options.append('--trace')
        if args.snapshot_seconds:
            options.append(f'--snapshot-seconds={args.snapshot_seconds}')
    # The harness owns the console interrupt handler and performs verified cleanup.
    sys.argv = [str(runner), '--kit', str(kit), '--serial', select_device(args.serial), *options]
    runpy.run_path(str(runner), run_name='__main__')


if __name__ == '__main__':
    main()
