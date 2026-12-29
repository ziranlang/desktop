#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
export testfile=ziran/ziran/modules/desktop/tests/file-manager.ts
ZX_NAMESPACE_ROOT="$PWD" dbus-run-session -- ziran/ziran/ziran run "$testfile"
ZX_NAMESPACE_ROOT=/ dbus-run-session -- timeout 20 sh -ec '
 ziran/ziran/ziran run "$testfile" & pid=$!
 name=org.freedesktop.FileManager1
 gdbus wait --session --timeout 10 "$name"
 send() {
   gdbus call --session --dest "$name" --object-path /org/freedesktop/FileManager1 --method "$name.$1" "$2" ""
 }
 if send ShowItems "[\"file://other/tmp/x\"]"; then exit 1; fi
 if send ShowItems "[\"https://localhost/\"]"; then exit 1; fi
 if send ShowItems "[\"sftp://user:pass@example.org/file\"]"; then exit 1; fi
 if send ShowItems "[\"dav://localhost/path?query\"]"; then exit 1; fi
 for kind in ShowFolders ShowItems ShowItemProperties; do
   send "$kind" "[\"file:///tmp/a%20b\",\"file://localhost/tmp/c\",\"dav://localhost/dir/a%20b\"]"
 done
 wait "$pid"
'
