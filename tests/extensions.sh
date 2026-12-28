#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
work=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$work"' EXIT
export ZX_EXTENSION_DIR="$work" ZX_NAMESPACE_ROOT=/
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME/Thunar/sendto" "$XDG_CONFIG_HOME/Thunar"
cat > "$XDG_CONFIG_HOME/Thunar/uca.xml" <<END
<actions><action><name>ZX copy</name><unique-id>zx-test-copy</unique-id>
<command>cp -- %f $work/plugin.png</command><patterns>*.png</patterns><image-files/>
</action></actions>
END
cat > "$XDG_DATA_HOME/Thunar/sendto/test.desktop" <<END
[Desktop Entry]
Type=Application
Name=ZX test recipient
Exec=/usr/bin/cp -- %f $work/received.png
MimeType=image/png;
END
convert -size 4x4 xc:red "$work/some picture.png"
ln "$work/some picture.png" "$work/SOME Picture.PNG"
python3 -c 'import sys,zipfile; zipfile.ZipFile(sys.argv[1],"w").close()' "$work/archive.zip"
export LC_ALL=C G_DEBUG=fatal-criticals
ziran/ziran/tools/private-display timeout 30 sh -ec '
  ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/extensions.ts & pid=$!
  win=$(timeout 20 xdotool search --sync --onlyvisible --name "^Image$" | head -1)
  test -n "$win"
  xdotool windowfocus "$win" key Escape
  win=$(timeout 6 xdotool search --sync --onlyvisible --name "^Uppercase / Lowercase$" | head -1)
  test -n "$win"
  sleep .2
  xdotool windowfocus "$win" key Return
  wait "$pid"
'
for n in 1 2 3 4 5; do
  if test -e "$work/received.png" && test -e "$work/plugin.png"; then break; fi
  sleep .2
done
cmp "$work/some picture.png" "$work/received.png"
cmp "$work/some picture.png" "$work/plugin.png"
