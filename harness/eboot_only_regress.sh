#!/bin/sh
# Exercises the EBOOT-only API in the host simulator.
set -eu
SIM="$1"
PORT="${2:-8098}"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
mkdir -p "$OUT"
RUN="$(mktemp -d "$OUT/eboot-run.XXXXXX")"
B="http://127.0.0.1:$PORT"
PID=""
cleanup() {
    if [ -n "$PID" ]; then kill "$PID" 2>/dev/null || true; wait "$PID" 2>/dev/null || true; fi
    rm -rf "$RUN"
}
trap cleanup EXIT HUP INT TERM

if curl -s -m 1 -o /dev/null "$B/api/status"; then
    echo "something already answers on $B" >&2
    exit 1
fi
mkdir -p "$RUN/usb0"
(cd "$RUN" && exec "$SIM" usb0 "$PORT" > "$RUN/sim.log" 2>&1) &
PID=$!
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    if curl -s -m 1 -o /dev/null "$B/api/status"; then break; fi
    sleep 0.25
done
curl -s -m 3 "$B/api/status" >/dev/null
curl -s -X POST -d 'queueDelay=7&split=1&dumpSubdir=dumps' "$B/api/whb/config" >/dev/null
curl -s -X POST -d 'title=PPSA01234' "$B/api/launch" >/dev/null

mounted=0
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24; do
    if curl -s -m 2 "$B/api/devices" | grep -q 'PPSA01234-app0'; then mounted=1; break; fi
    sleep 0.5
done
[ "$mounted" -eq 1 ] || { echo "simulator did not mount PPSA01234" >&2; exit 1; }

start="$(curl -sS -w '\n%{http_code}' -X POST -d 'app=PPSA01234-app0&target=usb0&only=eboot' "$B/api/dump")"
case "$start" in *'200') ;; *) echo "EBOOT-only start failed: $start" >&2; exit 1;; esac

status=""
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    status="$(curl -s -m 2 "$B/api/status")"
    case "$status" in *'"state":"done"'*) break;; *'"state":"failed"'*) echo "EBOOT-only job failed: $status" >&2; exit 1;; esac
    sleep 0.25
done
case "$status" in *'"state":"done"'*) ;; *) echo "EBOOT-only job did not finish: $status" >&2; exit 1;; esac

EBOOT="$RUN/usb0/dumps/PPSA01234-01.000.000-eboot.bin"
[ -f "$EBOOT" ] || { echo "EBOOT-only output is missing" >&2; exit 1; }
[ ! -d "$RUN/usb0/dumps/PPSA01234-app0" ] || { echo "full app folder was created" >&2; exit 1; }
[ "$(od -An -tx1 -N6 "$EBOOT" | tr -d ' \n')" = "7f454c460201" ] || { echo "output is not ELF64 little-endian" >&2; exit 1; }

existing="$(curl -s -w '\n%{http_code}' -X POST -d 'app=PPSA01234-app0&target=usb0&only=eboot' "$B/api/dump")"
case "$existing" in *'"exists":true'*'409') ;; *) echo "existing-file guard failed: $existing" >&2; exit 1;; esac

replace="$(curl -sS -w '\n%{http_code}' -X POST -d 'app=PPSA01234-app0&target=usb0&only=eboot&overwrite=1' "$B/api/dump")"
case "$replace" in *'200') ;; *) echo "EBOOT-only overwrite start failed: $replace" >&2; exit 1;; esac
sleep 1
[ -f "$EBOOT" ] || { echo "overwrite removed the EBOOT output" >&2; exit 1; }
[ "$(od -An -tx1 -N6 "$EBOOT" | tr -d ' \n')" = "7f454c460201" ] || { echo "overwritten output is not ELF64 little-endian" >&2; exit 1; }

echo "EBOOT-only API regression passed; only one ELF64 LE file was emitted."
