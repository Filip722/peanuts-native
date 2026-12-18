#!/bin/sh
# Usage: ADB=/path/to/adb ANDROID_SERIAL=<serial> [PN_PACKAGE=<test app id>] sh tools/heat_run.sh output.csv
# Start in gameplay. Sample on monotonic deadlines, refusing to overwrite a run.
set -eu
exec python3 - "$@" <<'PY'
import csv
import os
import re
import shlex
import statistics
import subprocess
import sys
import time

package = os.environ.get('PN_PACKAGE', 'dev.nxnative.android.arm32ag')
adb = [os.environ.get('ADB', 'adb'), '-s', os.environ['ANDROID_SERIAL'], 'shell']

def shell(command):
    return subprocess.check_output(adb + [command], text=True, timeout=8).strip()

pid = int(shell('pidof ' + package + ':game'))
log = shell('ls -t /sdcard/Android/data/' + package + '/files/logs/*.log | head -1')   # the running game's log: the newest
ticks = int(shell('getconf CLK_TCK'))
probe = r'''
for z in /sys/class/thermal/thermal_zone*; do
    read kind < "$z/type"
    case "$kind" in cpu-1-*) echo cpu "$(cat "$z/temp")";; gpuss-*) echo gpu "$(cat "$z/temp")";; esac
done
for c in 0 3 7; do cat /sys/devices/system/cpu/cpu$c/cpufreq/scaling_cur_freq; done
'''
threads = f'for d in /proc/{pid}/task/*; do read n < "$d/comm"; case "$n" in nxhost*) cat "$d/stat";; esac; done'
probe += '\nrun-as ' + package + ' sh -c ' + shlex.quote(threads)
probe += '\ntail -n 300 ' + shlex.quote(log) + " | grep 'pace up to frame' | tail -1"

def sample():
    lines = shell(probe).splitlines()
    temps = [max(int(s.split()[1]) for s in lines if s.startswith(key + ' '))/1000
             for key in ('cpu', 'gpu')]
    clocks = [int(s) for s in lines if s.isdecimal()]
    assert len(clocks) == 3
    usage = {}
    for line in lines:
        stat = re.match(r'^(\d+) \(.*\) (.*)$', line)
        if stat:
            fields = stat[2].split()
            usage[int(stat[1])] = int(fields[11]) + int(fields[12])
    if not usage:
        raise RuntimeError('Missing nxhost threads for selected game process')
    pace = re.search(r'pace up to frame (\d+) .*?; ([\d.]+) fps;.*?, (\d+) draws;', '\n'.join(lines))
    return temps, clocks, usage, pace.groups() if pace else ('', '', '')

with open(sys.argv[1], 'x', newline='') as out:
    writer = csv.writer(out)
    writer.writerow('elapsed_s,cpu_c,gpu_c,cpu0_khz,cpu3_khz,cpu7_khz,tid1,pct1,tid2,pct2,frame,fps,draws'.split(','))
    _, _, prior, first_pace = sample()
    start = prev = time.monotonic()
    rows = []
    fps = {}
    for i in range(1, 121):
        time.sleep(max(0, start + i*5 - time.monotonic()))
        temps, clocks, usage, pace = sample()
        now = time.monotonic()
        ranked = sorted(((round(100*(v-prior[k])/ticks/(now-prev), 2), k)
                         for k,v in usage.items() if k in prior), reverse=True)[:2]
        pairs = [x for pct,tid in ranked for x in (tid,pct)]
        writer.writerow([round(now-start, 2), *temps, *clocks, *pairs, *(['']*(4-len(pairs))), *pace])
        out.flush()
        rows.append(temps + clocks)
        if pace[0] and pace[0] != first_pace[0]:
            fps[pace[0]] = float(pace[1])
        prior, prev = usage, now
    for name, values in zip(('cpu_c','gpu_c','cpu0_khz','cpu3_khz','cpu7_khz'), zip(*rows)):
        print(name, 'median', statistics.median(values), 'p90', statistics.quantiles(values, n=10, method='inclusive')[8], 'mean', statistics.mean(values))
    print('distinct pace windows', len(fps), 'mean fps', statistics.mean(fps.values()) if fps else 'missing')
PY
