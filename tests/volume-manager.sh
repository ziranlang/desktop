#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../../.."
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export work modules=ziran/ziran/modules/desktop/tests
mkdir "$work/bin"
cat > "$work/bin/thunar-volman" <<'END'
#!/bin/sh
echo "start $*" >> "$work/log"
sleep .5
echo end >> "$work/log"
END
chmod 700 "$work/bin/thunar-volman"
test "$(ZX_NAMESPACE_ROOT="$work" ziran/ziran/ziran run "$modules/volume-manager.ts")" = denied
# Only this private network namespace receives the events.
PATH="$work/bin:$PATH" ZX_NAMESPACE_ROOT=/ WATCH_SECONDS=4 unshare -Urn sh -euc '
  send() { python3 "$modules/udev-event.py" "$@"; }
  ziran/ziran/ziran run "$modules/volume-manager.ts" > "$work/out" & pid=$!
  timeout 20 sh -c "until grep -q watching $work/out; do sleep .05; done"
  send add block /devices/test/one
  send add net /devices/test/ignored
  send add usb /devices/test/two
  send add input /devices/test/gone
  send remove input /devices/test/gone
  send change block /devices/test/disk
  send change block /devices/test/empty ID_CDROM=1
  send change block /devices/test/disc ID_CDROM=1 ID_CDROM_MEDIA=1
  wait "$pid"
'
for name in one two disc; do
  printf 'start --device-added /sys/devices/test/%s\nend\n' "$name"
done | diff - "$work/log"
