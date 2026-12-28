#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../../.."
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0
test_file=ziran/ziran/modules/desktop/tests/network.ts
ZX_NAMESPACE_ROOT="$PWD" dbus-run-session -- ziran/ziran/ziran run "$test_file"
ZX_NAMESPACE_ROOT=/ dbus-run-session -- /usr/bin/python3 - "$test_file" <<'PY'
import dbus, socket, subprocess, sys, time

bus = dbus.SystemBus()
def avahi(path, interface):
    return dbus.Interface(bus.get_object("org.freedesktop.Avahi", path),
                          "org.freedesktop.Avahi." + interface)

# Real discovery records on loopback only. No listener or remote connection.
group = avahi(avahi("/", "Server").EntryGroupNew(), "EntryGroup")
try:
    for service in ["_sftp-ssh._tcp", "_smb._tcp", "_webdav._tcp"]:
        group.AddService(socket.if_nametoindex("lo"), 0, 0, "ZX Loopback", service,
                         "", "", 12345, [])
    group.Commit()
    for _ in range(50):
        if group.GetState() == 2:
            break
        time.sleep(0.1)
    subprocess.run(["ziran/ziran/ziran", "run", sys.argv[1]], check=True, timeout=60)
finally:
    group.Free()
PY
