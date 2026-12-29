#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../../.."
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export LAUNCHER_TEST="$work/test.desktop"
printf '[Desktop Entry]\nType=Application\nName=Test\nIcon=org.example.Test\nExec=/usr/bin/touch %s/verified\n' "$work" > "$LAUNCHER_TEST"
export LINK_TEST="$work/link.desktop" XDG_DATA_HOME="$work/data"
printf '[Desktop Entry]\nType=Link\nName=Site\nURL=https://example.org/a%%20b\n' > "$LINK_TEST"
ln -s "$LAUNCHER_TEST" "$LAUNCHER_TEST.link.desktop"
for root in "$work" /; do
  ZX_NAMESPACE_ROOT="$root" ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/launcher.ts
done
chmod 700 "$LAUNCHER_TEST" "$LINK_TEST"
# Approval is stored in the GVfs metadata of a private session.
ZX_EXPECT_LABEL=1 ZX_NAMESPACE_ROOT=/ dbus-run-session -- ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/launcher.ts
sleep .3
test -f "$work/verified"
