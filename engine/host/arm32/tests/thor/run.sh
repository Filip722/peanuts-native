#!/bin/sh
# Select one connected AYN Thor with ANDROID_SERIAL when multiple devices are present.
set -eu
adb=${ADB:-adb}
apk=${1:?path to Probe15.apk}
app=dev.pnprobe.a32
test -s "$apk"
model=$("$adb" shell getprop ro.product.model | tr -d '\r')
case "$model" in *[Tt][Hh][Oo][Rr]*) ;; *) echo "Expected a Thor, stopping."; exit 1;; esac
page=$("$adb" shell getconf PAGE_SIZE | tr -d '\r')
echo "Testing $model, page $page"
"$adb" install --no-incremental -r "$apk"
"$adb" shell dumpsys package "$app" | grep 'versionCode=14 '
for attempt in 1 2 3; do
    echo "Cold start $attempt"
    "$adb" shell am start -W -S -n "$app/.MainActivity"
    pid=$("$adb" shell pidof -s "$app" | tr -d '\r')
    case "$pid" in ''|*[!0-9]*) echo "Probe did not stay running"; exit 1;; esac
    i=0
    while :; do
        result=$("$adb" logcat --pid="$pid" -d -t 100 -v raw -s A32Proof:I |
            grep -E '^(PASS|FAIL) Probe15 ' | tail -1)
        case "$result" in
            "PASS Probe15 8/8 | PN libnxhost.so | page $page | 4 GiB window | 3 paired rounds + 48 workers + callback isolation | heap + permissions + mapped stack + copy-back | CNTPCT + GetSystemTick + CNTVCT 8/8 | thread queries 16/16 | isolated TLS + stacks | workers 2/2 + parent trap join | persistent wait + cancel + sleep + reuse + shutdown | 2 NSOs + relocations | mock SVC + HLE | bad pin refused | fallback trapped | clean reload | PackEngine + private pin + mixed refusal + nxlaunch + guest exit + rc=0") echo "$result"; break;;
            FAIL*) echo "$result"; exit 1;;
        esac
        i=$((i+1))
        if [ "$i" -gt 40 ]; then
            "$adb" logcat --pid="$pid" -d -t 100 -v raw -s A32Proof:I
            echo "Missing verified Probe15 result"; exit 1
        fi
        sleep 1
    done
    sleep 1
    [ -z "$("$adb" shell pidof -s "$app:launch" | tr -d '\r')" ] || { echo "Host still running"; exit 1; }
    [ "$("$adb" shell pidof -s "$app" | tr -d '\r')" = "$pid" ] || exit 1
done
echo 'PASS Probe15 completed 3 cold starts'
