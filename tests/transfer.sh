#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
binary=$(mktemp "$TMPDIR/desktop-transfer-XXXXXX")
trap 'test ! -f "$binary" || unlink "$binary"' EXIT
cc -std=c99 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -I../host -I../../src tests/transfer.c -Wl,--gc-sections $(pkg-config --cflags --libs gio-unix-2.0 gmodule-no-export-2.0 gtk+-3.0 x11 xscrnsaver) -lm -Wl,--no-export-dynamic -o "$binary"
/usr/bin/python3 tests/webdav.py sh -ec '
  mkdir -p "$HOME/share/Documents/Board/Empty"
  echo notes > "$HOME/share/Documents/Board/.hidden"
  G_DEBUG=fatal-criticals "$1"
  diff -r "$HOME/share/Documents" "$HOME/Documents"
  diff -r "$HOME/Documents" "$HOME/share/Copy"
  test -z "$(ls -A "$HOME/share/Links")"
  test ! -e "$HOME/Copy"
' transfer "$binary"
