"""Run one program with a private disk service offering a USB stick and a disc.

GIO's own volume monitor talks to it. Set UDISKS_LOG to record each request.
The drives are plugged in shortly after the first program asks for them, because
GIO does not power off drives present when it starts. Nothing is mounted, and no system service or disk is used."""
import os
import sys
import time
from gi.repository import Gio, GLib

if '--serve' not in sys.argv:
    os.environ['UDISKS_LOG'] = os.path.abspath(os.environ.get('UDISKS_LOG', 'udisks.log'))
    # The outer bus acts as the system bus, the inner one as the session bus.
    script = '''export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"
/usr/bin/python3 "$0" --serve & service=$!
trap "kill $service 2>/dev/null || true" EXIT
gdbus wait --system --timeout 10 org.freedesktop.UDisks2
dbus-run-session -- "$@"'''
    os.execvp('dbus-run-session', ['dbus-run-session', '--', 'sh', '-ec', script,
                                   os.path.abspath(__file__), *sys.argv[1:]])

ROOT = '/org/freedesktop/UDisks2'
NAME = 'org.freedesktop.UDisks2.'


def raw(text):
    return GLib.Variant('ay', os.fsencode(text) + b'\0')


def drive(name, **more):
    values = dict(Vendor='Example', Model=name, Serial=name, Id=name, Revision='1', WWN='',
                  Media='', MediaCompatibility=[], MediaRemovable=False, MediaAvailable=True,
                  MediaChangeDetected=True, Removable=True, Ejectable=False, CanPowerOff=False,
                  Optical=False, OpticalBlank=False, ConnectionBus='usb', Seat='seat0',
                  SortKey='01' + name, SiblingId='')
    values.update(more)
    kinds = {str: 's', bool: 'b', list: 'as'}
    result = {key: GLib.Variant(kinds[type(value)], value) for key, value in values.items()}
    result.update(Size=GLib.Variant('t', 1 << 30), TimeDetected=GLib.Variant('t', 0),
                  TimeMediaDetected=GLib.Variant('t', 0), RotationRate=GLib.Variant('i', 0),
                  Configuration=GLib.Variant('a{sv}', {}))
    return result


def block(device, number, owner, label, kind):
    path = raw(device)
    result = dict(Device=path, PreferredDevice=path, Symlinks=GLib.Variant('aay', []),
                  DeviceNumber=GLib.Variant('t', number),
                  Size=GLib.Variant('t', 1 << 30), Drive=GLib.Variant('o', owner),
                  MDRaid=GLib.Variant('o', '/'), MDRaidMember=GLib.Variant('o', '/'),
                  CryptoBackingDevice=GLib.Variant('o', '/'),
                  Configuration=GLib.Variant('a(sa{sv})', []),
                  UserspaceMountOptions=GLib.Variant('as', []))
    for key, value in dict(Id=label, IdUsage='filesystem', IdType=kind, IdVersion='',
                           IdLabel=label, IdUUID=label + '-0001', HintName='', HintIconName='',
                           HintSymbolicIconName='').items():
        result[key] = GLib.Variant('s', value)
    for key, value in dict(ReadOnly=False, HintPartitionable=True, HintSystem=False,
                           HintIgnore=False, HintAuto=True).items():
        result[key] = GLib.Variant('b', value)
    return result


stick, disc = ROOT + '/drives/stick', ROOT + '/drives/disc'
objects = {
    ROOT + '/Manager': {NAME + 'Manager': {'Version': GLib.Variant('s', '2.10.1')}},
    stick: {NAME + 'Drive': drive('Stick', CanPowerOff=True)},
    disc: {NAME + 'Drive': drive('Disc', Ejectable=True, MediaRemovable=True)},
}
for path, device, number, owner, label, kind in (
        ('/block_devices/one', '/dev/example1', 65001, stick, 'STICK', 'vfat'),
        ('/block_devices/two', '/dev/example2', 65002, disc, 'DISC', 'ext4')):
    objects[ROOT + path] = {
        NAME + 'Block': block(device, number, owner, label, kind),
        NAME + 'Filesystem': {'MountPoints': GLib.Variant('aay', []),
                              'Size': GLib.Variant('t', 0)}}

plugged = {}

METHODS = {'Drive': '<method name="Eject"><arg type="a{sv}"/></method>'
                    '<method name="PowerOff"><arg type="a{sv}"/></method>'}


def interface(name, values):
    text = ''.join(f'<property name="{k}" type="{v.get_type_string()}" access="read"/>'
                   for k, v in values.items())
    node = f'<node><interface name="{name}">{text}{METHODS.get(name.split(".")[-1], "")}</interface></node>'
    return Gio.DBusNodeInfo.new_for_xml(node).interfaces[0]


def publish(bus):
    for path, parts in objects.items():
        for name, values in parts.items():
            bus.register_object(path, interface(name, values), call,
                                lambda b, s, p, i, key: plugged[p][i][key], None)


def plug(bus):
    now = GLib.Variant('t', time.time_ns() // 1000)
    for path, parts in objects.items():
        if path in plugged:
            continue
        if NAME + 'Drive' in parts:
            parts[NAME + 'Drive'].update(TimeDetected=now, TimeMediaDetected=now)
        plugged[path] = parts
        bus.emit_signal(None, ROOT, 'org.freedesktop.DBus.ObjectManager', 'InterfacesAdded',
                        GLib.Variant('(oa{sa{sv}})', (path, parts)))
    return False


def remove(bus, owner):
    for path in [p for p in plugged if p == owner or
                 (NAME + 'Block' in plugged[p] and
                  plugged[p][NAME + 'Block']['Drive'].get_string() == owner)]:
        names = list(plugged.pop(path))
        bus.emit_signal(None, ROOT, 'org.freedesktop.DBus.ObjectManager', 'InterfacesRemoved',
                        GLib.Variant('(oas)', (path, names)))


def call(bus, sender, path, name, method, args, invocation):
    if method == 'GetManagedObjects':
        invocation.return_value(GLib.Variant('(a{oa{sa{sv}}})', (plugged,)))
        if len(plugged) == 1:
            GLib.timeout_add(1500, plug, bus)
        return
    with open(os.environ['UDISKS_LOG'], 'a') as log:
        log.write(f'{method} {path.rsplit("/", 1)[1]}\n')
    invocation.return_value(None)
    if method in ('PowerOff', 'Eject'):
        remove(bus, path)


def acquired(bus, name):
    manager = '''<node><interface name="org.freedesktop.DBus.ObjectManager">
      <method name="GetManagedObjects"><arg type="a{oa{sa{sv}}}" direction="out"/></method>
      <signal name="InterfacesAdded"><arg type="o"/><arg type="a{sa{sv}}"/></signal>
      <signal name="InterfacesRemoved"><arg type="o"/><arg type="as"/></signal>
      </interface></node>'''
    bus.register_object(ROOT, Gio.DBusNodeInfo.new_for_xml(manager).interfaces[0], call, None, None)
    plugged[ROOT + '/Manager'] = objects[ROOT + '/Manager']
    publish(bus)


Gio.bus_own_name(Gio.BusType.SYSTEM, 'org.freedesktop.UDisks2', Gio.BusNameOwnerFlags.NONE,
                 acquired, None, lambda *_: sys.exit('Cannot own the private disk service'))
GLib.MainLoop().run()
