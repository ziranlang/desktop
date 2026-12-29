#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../../.."
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export LAUNCHER_TEST="$work/test.desktop"
printf '[Desktop Entry]\nType=Application\nName=Test\nIcon=org.example.Test\nExec=/usr/bin/touch %s/verified\n' "$work" > "$LAUNCHER_TEST"
ln -s "$LAUNCHER_TEST" "$LAUNCHER_TEST.link.desktop"
for root in "$work" /; do
  ZX_NAMESPACE_ROOT="$root" ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/launcher.ts
done
chmod 700 "$LAUNCHER_TEST"
ZX_EXPECT_LABEL=1 ZX_NAMESPACE_ROOT=/ ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/launcher.ts
sleep .3
test -f "$work/verified"
