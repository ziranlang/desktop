#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$work"' EXIT
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME"
export ZX_RECENT_FILE="$work/test with space.txt"
echo original > "$ZX_RECENT_FILE"
/usr/bin/python3 - <<'PY'
from gi.repository import GLib
from pathlib import Path
import os
items = GLib.BookmarkFile()
for path in [os.environ['ZX_RECENT_FILE'], '/private']:
    uri = Path(path).as_uri()
    items.set_mime_type(uri,'text/plain')
    items.add_application(uri, 'Viewer', 'viewer %u')
    items.set_is_private(uri,path=='/private')
items.to_file(os.environ['XDG_DATA_HOME']+'/recently-used.xbel')
PY
ziran/ziran/tools/private-display timeout 30 sh -ec '
  ZX_NAMESPACE_ROOT="$XDG_DATA_HOME" ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/recent.ts
  ZX_NAMESPACE_ROOT=/ ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/recent.ts
'
test "$(cat "$ZX_RECENT_FILE")" = original
! grep -q with%20space "$XDG_DATA_HOME/recently-used.xbel"
grep -q private "$XDG_DATA_HOME/recently-used.xbel"
