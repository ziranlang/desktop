"""Broadcast one udev event inside a private network namespace."""
import socket
import struct
import sys


def murmur(data):
    mask, m = 0xFFFFFFFF, 0x5BD1E995
    h = len(data)
    while len(data) >= 4:
        k = struct.unpack("=I", data[:4])[0] * m & mask
        k = (k ^ k >> 24) * m & mask
        h = h * m & mask ^ k
        data = data[4:]
    if data:
        h = (h ^ int.from_bytes(data, "little")) * m & mask
    h = (h ^ h >> 13) * m & mask
    return h ^ h >> 15


action, subsystem, path, *extra = sys.argv[1:]
fields = [f"ACTION={action}", f"DEVPATH={path}", f"SUBSYSTEM={subsystem}", "SEQNUM=1", *extra]
body = b"".join(field.encode() + b"\0" for field in fields)
hashed = murmur(subsystem.encode())
header = b"libudev\0" + struct.pack("!I", 0xFEEDCAFE) + struct.pack("=III", 40, 40, len(body))
header += struct.pack("!IIII", hashed, 0, 0, 0)
with socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 15) as link:
    link.sendto(header + body, (0, 2))
