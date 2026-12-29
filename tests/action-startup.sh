#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS DESKTOP_STARTUP_ID
export HARMONY_DESKTOP_RECOVERY=0 ZX_NAMESPACE_ROOT=/ ZX_TEST_STARTUP=1
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
export ZX_ACTION_DIR="$work"
cat >"$work/inspect" <<'SCRIPT'
#!/bin/sh
set -eu
test -n "$DESKTOP_STARTUP_ID"
printf '%s' "$1" > inspected
SCRIPT
chmod +x "$work/inspect"
cd ../../../..
ziran/ziran/tools/private-display dbus-run-session -- ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/devices.ts
for i in $(seq 1 30); do
  test ! -e "$work/inspected" || break
  sleep .1
done
test -f "$work/a b;\$HOME"
test "$(cat "$work/inspected")" = 'a b;%f'
