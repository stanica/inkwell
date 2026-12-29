#!/bin/sh
# Runs bt with its paths moved into a scratch directory and stubs for the chip
# and BlueZ, and checks that on another firmware it starts, loads and downloads
# nothing, that sleep ends a start that is still going well before Inkwell
# stops waiting for it, and that nothing starts while the Kindle sleeps.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
W=$(mktemp -d)
[ -n "$W" ] && [ -d "$W" ] || exit 1
A=$W/app R=$W/run/bluetooth-app
cleanup() {
    for p in "$R"/*.pid; do [ ! -s "$p" ] || kill "$(cat "$p")" 2>/dev/null || :; done
    rm -rf "${W:?}"
}
trap cleanup EXIT HUP INT TERM
mkdir -p "$W/bin" "$A/root/usr/lib/bluetooth" "$A/root/etc" "$W/proc/bluetooth" "$W/dev" "$W/run" "$W/fw/opt/brcm_4343w/bluetooth/firmware"
sed -e "s@/usr/local/apps/bluetooth@$A@g" -e "s@/run/bluetooth-app@$R@g" -e "s@/proc/1/root@$W/fw@" -e "s@/proc/bluetooth@$W/proc/bluetooth@g" \
    -e "s@/dev/uhid ]@$W/dev/uhid ]@" -e "s@test -e /dev/uhid@test -e $W/dev/uhid@" -e "s@^PATH=.*@PATH='$W/bin:$PATH'@" "$ROOT/src/bluetooth/bt" > "$A/bt"
if grep -nE '(^|[^a-zA-Z0-9_])/(proc/(1|bluetooth)|usr/local/apps|run/)|e /dev/uhid' "$A/bt" | grep -v '^[0-9]*:#'; then echo "bt: a path was not moved" >&2; exit 1; fi
: > "$W/fw/opt/brcm_4343w/bluetooth/firmware/BCM4343A1_001.002.009.0096.0416.hcd"
cat > "$A/btchip" <<EOF
#!/bin/sh
if [ "\$1" = check ]; then exit "\$(cat "$W/refuse")"; fi
echo "btchip" >> "$W/calls"
trap 'printf 0 > "$W/proc/bluetooth/btenable"; exit 0' TERM
printf 1 > "$W/proc/bluetooth/btenable"
i=0; while [ \$i -lt "\$(cat "$W/slow")" ]; do sleep 0.1; i=\$((i + 1)); done
: > "\$2"
while :; do sleep 0.1; done
EOF
cat > "$W/bin/stub" <<EOF
#!/bin/sh
echo "\${0##*/} \$*" >> "$W/calls"
case "\${0##*/} \$*" in
insmod*) : > "$W/dev/uhid" ;;
*dbus-uuidgen*) echo 0123 ;;
*dbus-daemon*) rm -f "$R/root/run/dbus/system_bus_socket"; exec python3 -c 'import os, socket, sys, time
os.chdir(sys.argv[1]); socket.socket(socket.AF_UNIX).bind("system_bus_socket"); time.sleep(60)' "$R/root/run/dbus" ;;
*bluetoothd*) exec sleep 60 ;;
*bluetoothctl*show*) echo "Powered: yes" ;;
esac
EOF
printf '#!/bin/sh\n' > "$A/root/usr/lib/bluetooth/bluetoothd"
chmod +x "$A/bt" "$A/btchip" "$W/bin/stub" "$A/root/usr/lib/bluetooth/bluetoothd"
for c in insmod apk chroot mount umount mknod sync; do ln -s stub "$W/bin/$c"; done
printf 0 > "$W/proc/bluetooth/btenable"
echo 0 > "$W/slow"
fail() { echo "bt: $1" >&2; cat "$W/calls" "$R/log" >&2 2>/dev/null || :; exit 1; }
status() { [ "$("$A/bt" status)" = "$1" ] || fail "$2: status is $("$A/bt" status), not $1"; }
ms() { echo $(($(date +%s%N) / 1000000)); }
quick() { # MS WHAT COMMAND...
    most=$1 what=$2 t0=$(ms); shift 2
    "$@" > "$W/out" || fail "$what failed"
    took=$(($(ms) - t0))
    [ $took -lt "$most" ] || fail "$what took $took ms"
}

# Another firmware, with Bluetooth left on from before an update.
echo 3 > "$W/refuse"; : > "$A/on"; : > "$W/calls"
status unsupported "another firmware"
for c in install on "scan 1" "pair 00:11:22:33:44:55"; do
    # shellcheck disable=SC2086
    if "$A/bt" $c > "$W/out"; then fail "$c on another firmware"; fi
    grep -q "^FAIL Only for" "$W/out" || fail "$c doesn't say why"
done
quick 2000 "wake on another firmware" "$A/bt" wake
printf 1 > "$W/proc/bluetooth/btenable" # whatever that means there, it stays
quick 2000 "sleep on another firmware" "$A/bt" sleep
sleep 0.5
[ ! -s "$W/calls" ] || fail "ran something on another firmware"
[ "$(cat "$W/proc/bluetooth/btenable")" = 1 ] || fail "touched the chip on another firmware"
printf 0 > "$W/proc/bluetooth/btenable"; rm "$A/on"

# The one it is for: on, asleep, awake, off.
echo 0 > "$W/refuse"
status off "at first"
"$A/bt" on > "$W/out" || fail "didn't turn on: $(cat "$W/out")"
status on "turned on"
for d in dev run; do # what inkwell-apps does in an update
    if rmdir "$A/root/$d" 2>/dev/null; then fail "an app update would remove $d"; fi
done
grep -q "insmod .*uhid-360278.ko" "$W/calls" || fail "didn't load the driver"
quick 5000 "sleep" "$A/bt" sleep
status starting "asleep"
[ "$(cat "$W/proc/bluetooth/btenable")" = 0 ] || fail "left the chip on for sleep"
quick 2000 "wake" "$A/bt" wake
i=0; while [ "$("$A/bt" status)" != on ]; do i=$((i + 1)); [ $i -lt 100 ] || fail "didn't come back after sleep"; sleep 0.1; done
"$A/bt" off > "$W/out"
status off "turned off"
rm -r "${A:?}/root/dev" "${A:?}/root/run" "${A:?}/root/var"
"$A/bt" on > "$W/out" || fail "didn't turn on without its folders"
"$A/bt" off > "$W/out"

# Sleep comes while the chip is still starting, and a start that is late.
: > "$A/on"; echo 100 > "$W/slow"
"$A/bt" wake; sleep 0.7
[ "$(cat "$W/proc/bluetooth/btenable")" = 1 ] || fail "the slow start didn't start"
quick 5000 "sleep during a start" "$A/bt" sleep
[ "$(cat "$W/proc/bluetooth/btenable")" = 0 ] || fail "left the chip on after an interrupted start"
echo 0 > "$W/slow"; : > "$W/calls"
BT_BACKGROUND=1 "$A/bt" wake || :
status starting "a late start"
if grep -q btchip "$W/calls"; then fail "started while the Kindle sleeps"; fi
"$A/bt" on > "$W/out" || fail "doesn't turn on again"
status on "on again"
"$A/bt" off > "$W/out"
echo "bt: refuses other firmware, and sleep ends a start: ok"
