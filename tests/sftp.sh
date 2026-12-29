#!/bin/sh
set -eu
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS SSH_AUTH_SOCK GNOME_KEYRING_CONTROL
export HARMONY_DESKTOP_RECOVERY=0 OMP_THREAD_LIMIT=1
exec unshare --map-current-user --keep-caps --net sh -ec '
  ip link set lo up
  exec setpriv --inh-caps=-all --ambient-caps=-all /usr/bin/python3 "$@"
' sftp "$(dirname "$0")/sftp.py" "$@"
