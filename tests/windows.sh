#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$work"' EXIT
cc -std=c99 -Wall -Wextra -Werror tests/windows.c $(pkg-config --cflags --libs gio-2.0) -o "$work/test"
cd "$work"
mkdir one two
dbus-run-session -- timeout 8 sh -ec '
  ./test one same & first=$!
  ./test two different & second=$!
  while ! test -f same || ! test -f different; do sleep .05; done
  ./test one send
  wait "$first"
  wait "$second"
'
