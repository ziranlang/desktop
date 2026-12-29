#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../../.."
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tests=ziran/ziran/modules/desktop/tests
UDISKS_LOG="$work/log" ZX_NAMESPACE_ROOT=/ /usr/bin/python3 $tests/udisks.py \
  timeout 25 ziran/ziran/ziran run $tests/removable.ts
printf '%s\n' 'PowerOff stick' 'Eject disc' | diff - "$work/log"
