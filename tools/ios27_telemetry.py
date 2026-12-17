"""Background Android battery, thermal, and CPU telemetry index for iOS 27 sessions.

Samples battery level, temperature, voltage, net current, power, CPU cluster
frequencies, load average, and SoC CPU/GPU thermal zones in a single lightweight
ADB shell call (~35 ms). Appends samples to JSONL and maintains a live Markdown
index under ``<kit>/telemetry/battery-cpu-index.md``.
"""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import datetime
import json
from pathlib import Path
import re
import subprocess
import sys
import threading
import time

TOOLS = Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
from ios27_device import KIT, select_device


STATUS_NAMES = {
    1: 'unknown',
    2: 'charging',
    3: 'discharging',
    4: 'not_charging',
    5: 'full',
}
HEALTH_NAMES = {
    1: 'unknown',
    2: 'good',
    3: 'overheat',
    4: 'dead',
    5: 'over_voltage',
    6: 'failure',
    7: 'cold',
}

_SAMPLE_SHELL = r'''
dumpsys battery 2>/dev/null | awk 'NR<=32{print} /Sending ACTION_BATTERY_CHANGED:/{last=$0} END{if(last)print last}'
echo "---LOAD---"
cat /proc/loadavg 2>/dev/null || true
echo "---CPU---"
for c in 0 6; do
  cur=$(cat /sys/devices/system/cpu/cpu$c/cpufreq/scaling_cur_freq 2>/dev/null || echo "")
  mx=$(cat /sys/devices/system/cpu/cpu$c/cpufreq/scaling_max_freq 2>/dev/null || echo "")
  echo "cpu$c $cur $mx"
done
echo "---THERM---"
for z in 13 14 16 17 23 24; do
  t=$(cat /sys/class/thermal/thermal_zone$z/type 2>/dev/null || true)
  v=$(cat /sys/class/thermal/thermal_zone$z/temp 2>/dev/null || true)
  [ -n "$t" ] && [ -n "$v" ] && echo "$t=$v"
done
'''


def _parse_int(text: str, pattern: str) -> int | None:
    m = re.search(pattern, text, re.M)
    return int(m.group(1)) if m else None


def parse_sample(raw: str, *, session: str = '', elapsed_s: float = 0.0, ts: str | None = None) -> dict:
    """Parse raw output from ``_SAMPLE_SHELL`` into a structured telemetry dict."""
    parts = raw.split('---LOAD---', 1)
    batt_txt = parts[0]
    rest = parts[1] if len(parts) > 1 else ''
    load_parts = rest.split('---CPU---', 1)
    load_txt = load_parts[0].strip()
    rest2 = load_parts[1] if len(load_parts) > 1 else ''
    cpu_parts = rest2.split('---THERM---', 1)
    cpu_txt = cpu_parts[0].strip()
    therm_txt = cpu_parts[1].strip() if len(cpu_parts) > 1 else ''

    level = _parse_int(batt_txt, r'^\s*level:\s*(-?\d+)')
    if level is None:
        level = _parse_int(batt_txt, r'\blevel:(-?\d+)')
    temp_tenth = _parse_int(batt_txt, r'^\s*temperature:\s*(-?\d+)')
    if temp_tenth is None:
        temp_tenth = _parse_int(batt_txt, r'\btemperature:(-?\d+)')
    voltage_mv = _parse_int(batt_txt, r'^\s*voltage:\s*(-?\d+)')
    if voltage_mv is None:
        voltage_mv = _parse_int(batt_txt, r'\bvoltage:(-?\d+)')
    status_code = _parse_int(batt_txt, r'^\s*status:\s*(\d+)')
    health_code = _parse_int(batt_txt, r'^\s*health:\s*(\d+)')
    cur_now_ua = _parse_int(batt_txt, r'^\s*current now:\s*(-?\d+)')

    # Prefer Samsung's ACTION_BATTERY_CHANGED current_avg if present alongside current_now
    cur_avg_matches = re.findall(r'\bcurrent_avg:(-?\d+)', batt_txt)
    cur_avg_ua = int(cur_avg_matches[-1]) if cur_avg_matches else None
    effective_ua = cur_now_ua if cur_now_ua is not None else cur_avg_ua
    # Android/Samsung reports microamps on SM-S936U1 (values typically 10,000..3,000,000)
    current_ma = round(effective_ua / 1000.0, 1) if effective_ua is not None else None
    current_avg_ma = round(cur_avg_ua / 1000.0, 1) if cur_avg_ua is not None else None

    temp_c = round(temp_tenth / 10.0, 1) if temp_tenth is not None else None
    power_w = round((voltage_mv * current_ma) / 1_000_000.0, 2) if (voltage_mv is not None and current_ma is not None) else None

    ac = bool(re.search(r'AC powered:\s*true', batt_txt, re.I))
    usb = bool(re.search(r'USB powered:\s*true', batt_txt, re.I))
    plug = 'ac' if ac else ('usb' if usb else 'battery')

    load_1m = load_5m = load_15m = None
    running_tasks = None
    if load_txt:
        toks = load_txt.split()
        if len(toks) >= 3:
            try:
                load_1m, load_5m, load_15m = float(toks[0]), float(toks[1]), float(toks[2])
            except ValueError:
                pass
        if len(toks) >= 4 and '/' in toks[3]:
            running_tasks = toks[3]

    cpu_mhz = {}
    for line in cpu_txt.splitlines():
        toks = line.split()
        if len(toks) >= 2 and toks[0].startswith('cpu'):
            try:
                cur_m = int(toks[1]) // 1000
                max_m = int(toks[2]) // 1000 if len(toks) >= 3 else None
                cpu_mhz[toks[0]] = {'cur': cur_m, 'max': max_m}
            except ValueError:
                pass

    cpu_temps = []
    gpu_temps = []
    for line in therm_txt.splitlines():
        if '=' not in line:
            continue
        k, v = line.split('=', 1)
        try:
            mc = int(v.strip())
        except ValueError:
            continue
        c = round(mc / 1000.0, 1) if abs(mc) > 1000 else round(float(mc), 1)
        if 'gpu' in k.lower():
            gpu_temps.append(c)
        elif 'cpu' in k.lower():
            cpu_temps.append(c)

    return {
        'ts': ts or datetime.datetime.now().isoformat(timespec='seconds'),
        'session': session,
        'elapsed_s': round(elapsed_s, 1),
        'battery_pct': level,
        'temp_c': temp_c,
        'voltage_mv': voltage_mv,
        'current_ma': current_ma,
        'current_avg_ma': current_avg_ma,
        'power_w': power_w,
        'status': STATUS_NAMES.get(status_code or 0, str(status_code or 'unknown')),
        'health': HEALTH_NAMES.get(health_code or 0, str(health_code or 'unknown')),
        'plug': plug,
        'load_1m': load_1m,
        'load_5m': load_5m,
        'load_15m': load_15m,
        'tasks': running_tasks,
        'cpu0_mhz': cpu_mhz.get('cpu0', {}).get('cur'),
        'cpu0_max_mhz': cpu_mhz.get('cpu0', {}).get('max'),
        'cpu6_mhz': cpu_mhz.get('cpu6', {}).get('cur'),
        'cpu6_max_mhz': cpu_mhz.get('cpu6', {}).get('max'),
        'soc_cpu_temp_c': max(cpu_temps) if cpu_temps else None,
        'soc_gpu_temp_c': max(gpu_temps) if gpu_temps else None,
    }


def sample_device(serial: str, *, session: str = '', elapsed_s: float = 0.0, timeout: int = 10) -> dict | None:
    try:
        res = subprocess.run(
            ['adb', '-s', serial, 'shell', _SAMPLE_SHELL],
            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=timeout,
        )
    except Exception:
        return None
    if res.returncode != 0 or not res.stdout.strip():
        return None
    return parse_sample(res.stdout, session=session, elapsed_s=elapsed_s)


def summarize_samples(samples: list[dict], session: str) -> dict:
    if not samples:
        return {'session': session, 'samples': 0}
    first, last = samples[0], samples[-1]
    pcts = [s['battery_pct'] for s in samples if s.get('battery_pct') is not None]
    temps = [s['temp_c'] for s in samples if s.get('temp_c') is not None]
    currs = [s['current_ma'] for s in samples if s.get('current_ma') is not None]
    loads = [s['load_1m'] for s in samples if s.get('load_1m') is not None]
    soc_cpus = [s['soc_cpu_temp_c'] for s in samples if s.get('soc_cpu_temp_c') is not None]
    soc_gpus = [s['soc_gpu_temp_c'] for s in samples if s.get('soc_gpu_temp_c') is not None]
    c0s = [s['cpu0_mhz'] for s in samples if s.get('cpu0_mhz') is not None]
    c6s = [s['cpu6_mhz'] for s in samples if s.get('cpu6_mhz') is not None]
    overheat = any(s.get('health') == 'overheat' or (s.get('temp_c') or 0) >= 50.0 for s in samples)
    return {
        'session': session,
        'started': first.get('ts'),
        'ended': last.get('ts'),
        'duration_s': round(last.get('elapsed_s', 0.0) - first.get('elapsed_s', 0.0), 1),
        'samples': len(samples),
        'battery_start_pct': pcts[0] if pcts else None,
        'battery_end_pct': pcts[-1] if pcts else None,
        'battery_delta_pct': (pcts[-1] - pcts[0]) if len(pcts) >= 2 else 0,
        'temp_start_c': temps[0] if temps else None,
        'temp_end_c': temps[-1] if temps else None,
        'temp_peak_c': max(temps) if temps else None,
        'current_avg_ma': round(sum(currs) / len(currs), 1) if currs else None,
        'current_min_ma': min(currs) if currs else None,
        'load_peak_1m': max(loads) if loads else None,
        'soc_cpu_peak_c': max(soc_cpus) if soc_cpus else None,
        'soc_gpu_peak_c': max(soc_gpus) if soc_gpus else None,
        'cpu0_mhz_range': f'{min(c0s)}–{max(c0s)}' if c0s else None,
        'cpu6_mhz_range': f'{min(c6s)}–{max(c6s)}' if c6s else None,
        'thermal_cutoff': overheat,
    }


def format_summary_line(summary: dict) -> str:
    b0 = summary.get('battery_start_pct')
    b1 = summary.get('battery_end_pct')
    bd = summary.get('battery_delta_pct')
    t0 = summary.get('temp_start_c')
    t1 = summary.get('temp_end_c')
    tp = summary.get('temp_peak_c')
    ca = summary.get('current_avg_ma')
    cm = summary.get('current_min_ma')
    cp = summary.get('soc_cpu_peak_c')
    gp = summary.get('soc_gpu_peak_c')
    lp = summary.get('load_peak_1m')
    b_str = f'{b0}%->{b1}% ({bd:+d}%)' if (b0 is not None and b1 is not None) else 'n/a'
    t_str = f'{t0}->{t1}°C (peak {tp}°C)' if tp is not None else 'n/a'
    c_str = f'avg {ca:+.0f}mA (peak drain {cm:+.0f}mA)' if (ca is not None and cm is not None) else 'n/a'
    soc_str = f'CPU {cp}°C / GPU {gp}°C / load {lp}' if cp is not None else f'load {lp}'
    return f'[telemetry] Battery {b_str} | Temp {t_str} | {c_str} | SoC {soc_str}'


def update_index(telemetry_dir: Path, latest: dict | None = None, summary: dict | None = None) -> Path:
    """Update JSONL session index and human-readable Markdown battery/CPU index."""
    telemetry_dir.mkdir(parents=True, exist_ok=True)
    if latest is not None:
        (telemetry_dir / 'battery-cpu-latest.json').write_text(json.dumps(latest, indent=2) + '\n', encoding='utf-8')

    sessions_path = telemetry_dir / 'battery-cpu-sessions.jsonl'
    sessions: list[dict] = []
    if sessions_path.is_file():
        for line in sessions_path.read_text(encoding='utf-8', errors='replace').splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                sessions.append(json.loads(line))
            except json.JSONDecodeError:
                continue
    if summary is not None and summary.get('samples', 0) > 0:
        # Replace existing row for same session (live updates) or append new
        sessions = [s for s in sessions if s.get('session') != summary.get('session')]
        sessions.append(summary)
        sessions_path.write_text(''.join(json.dumps(s) + '\n' for s in sessions), encoding='utf-8')

    md_path = telemetry_dir / 'battery-cpu-index.md'
    lines = [
        '# Galaxy S25+ Battery & CPU Telemetry Index',
        '',
        f'_Last updated: {datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")}_',
        '',
    ]
    if latest is not None:
        lines.extend([
            '## Latest Live Snapshot',
            '',
            f'- **Session:** `{latest.get("session") or "standalone"}` (T+{latest.get("elapsed_s", 0):.0f}s)',
            f'- **Battery:** **{latest.get("battery_pct")}%** ({latest.get("status")}, plug=`{latest.get("plug")}`, health=`{latest.get("health")}`, {latest.get("voltage_mv")} mV)',
            f'- **Battery Temp / Current:** **{latest.get("temp_c")} °C** | **{latest.get("current_ma")} mA** ({latest.get("power_w")} W)',
            f'- **CPU / GPU SoC:** CPU **{latest.get("soc_cpu_temp_c")} °C**, GPU **{latest.get("soc_gpu_temp_c")} °C**, load **{latest.get("load_1m")} / {latest.get("load_5m")} / {latest.get("load_15m")}** (tasks `{latest.get("tasks")}`)',
            f'- **CPU Clocks:** little `cpu0` **{latest.get("cpu0_mhz")}/{latest.get("cpu0_max_mhz")} MHz**, prime `cpu6` **{latest.get("cpu6_mhz")}/{latest.get("cpu6_max_mhz")} MHz**',
            '',
        ])
    lines.extend([
        '## Session History (newest first)',
        '',
        '| Session | Started | Dur | Battery | Batt Temp (Peak) | Avg / Peak Drain | SoC CPU / GPU Peak | Peak Load | Prime MHz | Cutoff |',
        '|---|---|---:|---|---|---|---|---|---:|---|',
    ])
    for s in reversed(sessions[-40:]):
        b0, b1, bd = s.get('battery_start_pct'), s.get('battery_end_pct'), s.get('battery_delta_pct', 0)
        batt = f'{b0}% -> {b1}% ({bd:+d}%)' if b0 is not None else 'n/a'
        temp = f'{s.get("temp_start_c")} -> {s.get("temp_end_c")}°C ({s.get("temp_peak_c")}°C)' if s.get('temp_peak_c') is not None else 'n/a'
        ca, cm = s.get('current_avg_ma'), s.get('current_min_ma')
        curr = f'{ca:+.0f} / {cm:+.0f} mA' if (ca is not None and cm is not None) else 'n/a'
        soc = f'{s.get("soc_cpu_peak_c")} / {s.get("soc_gpu_peak_c")}°C' if s.get('soc_cpu_peak_c') is not None else 'n/a'
        started = (s.get('started') or '')[-8:]
        cutoff = 'YES' if s.get('thermal_cutoff') else 'no'
        lines.append(
            f'| `{s.get("session")}` | {started} | {s.get("duration_s", 0):.0f}s | {batt} | {temp} | {curr} | {soc} | {s.get("load_peak_1m")} | {s.get("cpu6_mhz_range") or "n/a"} | {cutoff} |'
        )
    lines.append('')
    md_path.write_text('\n'.join(lines), encoding='utf-8')
    return md_path


@contextmanager
def telemetry_session(
    kit: Path,
    serial: str,
    session_name: str,
    *,
    interval_s: float = 15.0,
    battery_floor_pct: int = 32,
    temp_warn_c: float = 48.0,
    record: dict | None = None,
):
    """Run a background battery/thermal/CPU sampler for the duration of a boot."""
    tdir = kit / 'telemetry'
    tdir.mkdir(parents=True, exist_ok=True)
    samples_path = tdir / 'battery-cpu-samples.jsonl'
    stop = threading.Event()
    samples: list[dict] = []
    t0 = time.monotonic()
    warned_batt = False
    warned_temp = False

    def collect_one():
        nonlocal warned_batt, warned_temp
        s = sample_device(serial, session=session_name, elapsed_s=time.monotonic() - t0)
        if not s:
            return
        samples.append(s)
        with samples_path.open('a', encoding='utf-8') as f:
            f.write(json.dumps(s) + '\n')
        summary = summarize_samples(samples, session_name)
        update_index(tdir, latest=s, summary=summary)
        pct = s.get('battery_pct')
        tc = s.get('temp_c')
        if pct is not None and pct <= battery_floor_pct and not warned_batt:
            warned_batt = True
            print(f'[telemetry] WARNING: Battery at {pct}% (floor={battery_floor_pct}%) | Temp {tc}°C', flush=True)
        if tc is not None and tc >= temp_warn_c and not warned_temp:
            warned_temp = True
            print(f'[telemetry] WARNING: Battery temp {tc}°C (health={s.get("health")}) | Battery {pct}%', flush=True)

    def loop():
        while not stop.is_set():
            collect_one()
            stop.wait(interval_s)

    thread = threading.Thread(target=loop, name='ios27-telemetry', daemon=True)
    thread.start()
    try:
        yield samples
    finally:
        stop.set()
        thread.join(timeout=6)
        collect_one()
        summary = summarize_samples(samples, session_name)
        if summary.get('samples', 0) > 0:
            update_index(tdir, latest=samples[-1], summary=summary)
            print(format_summary_line(summary), flush=True)
            if record is not None:
                record['telemetry_summary'] = summary
                record['telemetry_index'] = str(tdir / 'battery-cpu-index.md')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', type=Path, default=KIT)
    parser.add_argument('--serial')
    parser.add_argument('--once', action='store_true', help='capture one live snapshot and update the index')
    parser.add_argument('--watch', action='store_true', help='continuously record samples in the foreground')
    parser.add_argument('--interval', type=float, default=15.0, help='sampling interval in seconds')
    parser.add_argument('--report', action='store_true', help='print the current battery-cpu-index.md')
    parser.add_argument('--session', default='watch', help='session tag for standalone sampling')
    args = parser.parse_args()

    tdir = args.kit.resolve() / 'telemetry'
    if args.report:
        md = tdir / 'battery-cpu-index.md'
        if not md.is_file():
            print('No telemetry index yet:', md)
            return
        print(md.read_text(encoding='utf-8', errors='replace'))
        return

    serial = select_device(args.serial)
    if args.watch:
        print(f'Recording battery/CPU telemetry for {serial} every {args.interval:.0f}s (Ctrl+C to stop)...', flush=True)
        try:
            with telemetry_session(args.kit.resolve(), serial, args.session, interval_s=args.interval):
                while True:
                    time.sleep(1)
        except KeyboardInterrupt:
            pass
        return

    s = sample_device(serial, session=args.session, elapsed_s=0.0)
    if not s:
        raise SystemExit(f'Failed to sample device {serial}')
    tdir.mkdir(parents=True, exist_ok=True)
    with (tdir / 'battery-cpu-samples.jsonl').open('a', encoding='utf-8') as f:
        f.write(json.dumps(s) + '\n')
    md = update_index(tdir, latest=s)
    print(json.dumps(s, indent=2))
    print(f'Updated {md}')


if __name__ == '__main__':
    main()
