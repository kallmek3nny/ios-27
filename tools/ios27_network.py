"""Serve Android address lookups and prepare the ARM64 simulator's network stores."""
import base64
from contextlib import contextmanager
from hashlib import sha256
import ipaddress
import json
import plistlib
import re
import shlex
import subprocess
import uuid


def dns_paths(base, session):
    if not re.fullmatch(r'pfx-sim-[0-9a-f]{8}', session):
        raise ValueError('Invalid DNS session name')
    return f'{base}/bin/dns-{session}', f'{base}/tmp/{session}.dns'


def recover_dns(kit, directory, base, remote, runas):
    """Match network files to a private launch directory before recovering them."""
    session = directory.name
    manifest = directory / 'dns-session.json'
    if manifest.exists():
        info = json.loads(manifest.read_bytes())
        if info['session'] != session:
            raise ValueError('DNS recovery record belongs to a different UI session')
        prefix, digest = info['prefix'], info['sha256']
    else:
        # The first network-enabled kit only saved the prefix at shutdown.
        expected = '/Volumes/SystemRoot' + remote + '/' + session + '-ios27-nonblocking-syslog.dylib'
        matches = []
        for report in kit.glob('pfx-sim-????????.json'):
            data = report.read_bytes()
            if expected.encode() not in data:
                continue
            boot = json.loads(data)
            if (boot.get('android_dns_sha256') and boot.get('prefix') == base + '/' + report.stem and
                    boot.get('simulator_environment_overrides', {}).get('DYLD_INSERT_LIBRARIES') == expected):
                matches.append((report.stem, boot['android_dns_sha256']))
        if not matches:
            return
        if len(matches) != 1:
            raise ValueError('Ambiguous DNS recovery records')
        prefix, digest = matches[0]
    if not re.fullmatch(r'[0-9a-f]{64}', digest):
        raise ValueError('Invalid DNS helper checksum')
    program, address = dns_paths(base, prefix)
    cleanup = '''set -e
if test -e "$1"; then
    actual=$(sha256sum "$1")
    test "${actual%% *}" = "$2"
    rm "$1"
fi
if test -S "$3"; then rm "$3"; fi'''
    runas('sh', '-c', cleanup, 'sh', program, digest, address)


@contextmanager
def dns_session(kit, serial, package, base, session, seconds, record, directory=None):
    """Keep the private resolver alive only while the boot command owns stdin."""
    data = (kit / 'android-simulator-dns').read_bytes()
    digest = sha256(data).hexdigest()
    if digest != json.loads((kit / 'android-simulator-dns.json').read_bytes())['sha256']:
        raise ValueError('Android DNS helper checksum mismatch')
    program, address = dns_paths(base, session)
    adb = ['adb', '-s', serial, 'shell', '-T']

    def command(*args):
        return [*adb, shlex.join(('run-as', package, *args))]

    # Android 15+ blocks outbound sockets and dnsproxyd for UIDs in APP_BACKGROUND
    # when running headless (no foreground Android Activity). Add the host app to
    # the deviceidle allowlist so DNS and guest networking work reliably.
    subprocess.run(['adb', '-s', serial, 'shell', 'dumpsys', 'deviceidle', 'whitelist', '+' + package],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)

    if directory:
        with (directory / 'dns-session.json').open('x') as output:
            json.dump({'session': directory.name, 'prefix': session, 'sha256': digest}, output)
    create = 'set -Ce\numask 077\ntest ! -e "$2"\nbase64 -d > "$1"\nchmod 700 "$1"\nsha256sum "$1"'
    result = subprocess.check_output(command('sh', '-c', create, 'sh', program, address),
                                     input=base64.b64encode(data), timeout=30)
    if result.split()[0].decode() != digest:
        raise ValueError('Staged DNS helper checksum mismatch')
    record['android_dns_sha256'] = digest
    try:
        with (kit / (session + '-dns.log')).open('xb') as log:
            helper = subprocess.Popen(command('timeout', '-s', 'KILL', str(seconds + 60), program, address),
                                      stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT)
            try:
                ready = 'for i in 1 2 3 4 5; do test -S "$1" && exit 0; sleep 1; done; exit 1'
                subprocess.run(command('sh', '-c', ready, 'sh', address), timeout=10, check=True)
                yield
            finally:
                helper.stdin.close()
                try:
                    record['android_dns_exit'] = helper.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    helper.kill()
                    helper.wait(timeout=5)
                    record['android_dns_timed_out'] = True
    finally:
        # Neither path pre-existed this session. Never remove a different binary.
        cleanup = '''set -e
actual=$(sha256sum "$1")
test "${actual%% *}" = "$2"
rm "$1"
if test -S "$3"; then rm "$3"; fi'''
        try:
            subprocess.run(command('sh', '-c', cleanup, 'sh', program, digest, address), check=True, timeout=15)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            record['android_dns_cleanup_pending'] = True
            if not directory:
                raise
            print('DNS cleanup pending for', directory.name, flush=True)


def android_link(report):
    # Android can keep Wi-Fi, mobile data and VPN links active concurrently.
    # Only mirror the device's selected default network.
    default = re.search(r'Active default network:\s*(\d+)', report)
    if not default:
        raise ValueError('No active Android network')
    prefix = 'NetworkAgentInfo{network{' + default[1] + '}'
    line = next((s for s in report.splitlines() if s.strip().startswith(prefix)), '')
    interface = re.search(r'\bInterfaceName: ([a-zA-Z0-9_.-]+)\b', line)
    if not interface:
        raise ValueError('Cannot read the active Android interface')
    name = interface[1]

    def values(field):
        group = re.search(r'\b' + field + r':\s*\[([^\]]*)\]', line)
        return [item.strip().lstrip('/') for item in group[1].split(',') if item.strip()] if group else []

    addresses = [ipaddress.ip_interface(item) for item in values('LinkAddresses')]
    ipv4 = [ip for ip in addresses if ip.version == 4 and not ip.ip.is_link_local]
    ipv6 = [ip for ip in addresses if ip.version == 6 and not ip.ip.is_link_local]
    route = next((row.split() for row in values('Routes') if row.startswith('0.0.0.0/0 -> ')
                  and len(row.split()) >= 4 and row.split()[3] == name), None)
    if not ipv4 or not route:
        raise ValueError('The simulator network bridge needs an IPv4 default route')
    router = str(ipaddress.IPv4Address(route[2]))
    dns = [str(ipaddress.ip_address(server)) for server in values('DnsAddresses')]
    if not dns:
        raise ValueError('The active Android network has no DNS servers')
    service = str(uuid.uuid5(uuid.NAMESPACE_URL, 'ios27-network/' + name)).upper()
    setup = 'Setup:/Network/Service/' + service
    state = 'State:/Network/Service/' + service
    link = 'State:/Network/Interface/' + name
    v4 = {'Addresses': [str(n.ip) for n in ipv4], 'SubnetMasks': [str(n.netmask) for n in ipv4]}
    keys = {
        'Setup:/Network/Global/IPv4': {'ServiceOrder': [service]},
        setup: {'UserDefinedName': name},
        setup + '/Interface': {'DeviceName': name, 'Hardware': 'Ethernet', 'Type': 'Ethernet',
                               'UserDefinedName': name},
        setup + '/IPv4': {'ConfigMethod': 'DHCP'},
        setup + '/IPv6': {'ConfigMethod': 'Automatic'},
        setup + '/DNS': {},
        state + '/IPv4': dict(v4, Router=router, InterfaceName=name),
        state + '/DNS': {'ServerAddresses': dns},
        link + '/Link': {'Active': True},
        link + '/IPv4': v4,
    }
    if ipv6:
        v6 = {'Addresses': [str(n.ip) for n in ipv6], 'PrefixLength': [n.network.prefixlen for n in ipv6]}
        keys[state + '/IPv6'] = dict(v6, InterfaceName=name)
        keys[link + '/IPv6'] = v6
    return keys


def prepare_network(kit, adb, suffix, remote, runtime, stage):
    name = 'guest-network-store-simulator'
    build = json.loads((kit / (name + '-build.json')).read_bytes())
    binary = (kit / name).read_bytes()
    if build['platform'] != 7 or sha256(binary).hexdigest() != build['sha256']:
        raise ValueError('Incorrect network helper build or checksum')
    report = subprocess.check_output([*adb, 'dumpsys', 'connectivity'], text=True, errors='replace', timeout=15)
    snapshot = plistlib.dumps(android_link(report), fmt=plistlib.FMT_BINARY)
    config = remote + '/data/var/run/' + suffix + '-network.plist'
    program = '/usr/libexec/ios27-network.' + suffix
    stage(config, snapshot, False)
    stage(runtime + program, binary, True)
    # SimulatorSupport mirrors the host dynamic store. Run a second instance
    # without plugins so it can serve that store without mirroring itself.
    service = 'com.apple.SystemConfiguration.configd'
    return [
        {'Label': 'org.ios27.host-configd', 'ProgramArguments': ['/usr/libexec/configd_sim', '-b'],
         'EnvironmentVariables': {'SCD_SERVER': service}, 'MachServices': {service: True}},
        {'Label': 'org.ios27.network', 'ProgramArguments': [program, '/Volumes/SystemRoot' + config],
         'RunAtLoad': True},
    ]
