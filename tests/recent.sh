#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$work"' EXIT
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME/applications"
cat > "$XDG_DATA_HOME/applications/zx-viewer.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Test Viewer
Exec=/bin/true %f
MimeType=text/plain;
EOF
export ZX_PRIVATE_FILE="$work/private.txt"
echo private > "$ZX_PRIVATE_FILE"
export ZX_RECENT_FILE="$work/test with space.txt"
echo original > "$ZX_RECENT_FILE"
/usr/bin/python3 - <<'PY'
from gi.repository import GLib
from pathlib import Path
import os
items = GLib.BookmarkFile()
for path in [os.environ['ZX_RECENT_FILE'], os.environ['ZX_PRIVATE_FILE']]:
    uri = Path(path).as_uri()
    items.set_mime_type(uri,'text/plain')
    items.add_application(uri, 'Viewer', 'viewer %u')
    items.set_is_private(uri,path==os.environ['ZX_PRIVATE_FILE'])
items.to_file(os.environ['XDG_DATA_HOME']+'/recently-used.xbel')
PY
ziran/ziran/tools/private-display timeout 30 sh -ec '
  ZX_NAMESPACE_ROOT="$XDG_DATA_HOME" ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/recent.ts
  ZX_NAMESPACE_ROOT=/ ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/recent.ts
  mkdir -p "$XDG_CONFIG_HOME/gtk-3.0"
  printf "[Settings]\ngtk-recent-files-enabled=false\n" > "$XDG_CONFIG_HOME/gtk-3.0/settings.ini"
  ZX_HISTORY_DISABLED=1 ZX_NAMESPACE_ROOT=/ ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/recent.ts
'
test "$(cat "$ZX_RECENT_FILE")" = original
! grep -q with%20space "$XDG_DATA_HOME/recently-used.xbel"
grep -q private "$XDG_DATA_HOME/recently-used.xbel"
