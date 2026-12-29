"""Run one program against a temporary real WebDAV share on loopback."""
import ctypes as c
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from gi.repository import GLib
from desktop_workers import supervise_workers

with tempfile.TemporaryDirectory() as work, supervise_workers():
    root = Path(work)
    share = root / 'share'
    (share / 'Documents').mkdir(parents=True)
    (share / 'Documents' / 'file name.txt').write_text('from WebDAV')
    (root / 'Downloads').mkdir()
    (root / 'replacement-content').write_bytes(b'new data')
    applications = root / 'data' / 'applications'
    applications.mkdir(parents=True)
    (root / 'config').mkdir()
    viewer = root / 'viewer'
    viewer.write_text('#!/bin/sh\nprintf "%s" "$1" > "$HOME/opened-uri$2"\n')
    viewer.chmod(0o700)
    (applications / 'test-viewer.desktop').write_text(
        f'[Desktop Entry]\nType=Application\nName=Test Viewer\nExec={viewer} %u\nMimeType=text/plain;\n')
    for name, arg in [('alternate', '%u'), ('local-only', '%f')]:
        (applications / f'{name}.desktop').write_text(
            f'[Desktop Entry]\nType=Application\nName={name}\nExec={viewer} {arg} {name}\nMimeType=text/plain;\n')
    (root / 'config' / 'mimeapps.list').write_text('[Default Applications]\ntext/plain=test-viewer.desktop;\n')
    dav = c.CDLL('libphodav-3.0.so.0')
    dav.phodav_server_new.restype = c.c_void_p
    server = c.c_void_p(dav.phodav_server_new(os.fsencode(share)))
    dav.phodav_server_get_soup_server.restype = c.c_void_p
    soup = c.c_void_p(dav.phodav_server_get_soup_server(server))
    if not dav.soup_server_listen_local(soup, 0, 0, None):
        raise RuntimeError('Unable to listen locally')
    dav.soup_server_get_uris.restype = c.POINTER(c.c_void_p)
    uri = c.c_void_p(dav.soup_server_get_uris(soup)[0])
    port = dav.g_uri_get_port(uri)
    assert 0 < port <= 65535
    os.environ.update(HOME=work, XDG_DATA_HOME=work+'/data', XDG_CONFIG_HOME=work+'/config',
                      XDG_STATE_HOME=work+'/state', ZX_NAMESPACE_ROOT='/',
                      ZX_DAV=f'dav://127.0.0.1:{port}/')
    loop = GLib.MainLoop()
    thread = threading.Thread(target=loop.run)
    thread.start()
    try:
        subprocess.run(['dbus-run-session','--','timeout','40',*sys.argv[1:]], check=True)
        assert (root/'Downloads'/'file name.txt').read_text() == 'from WebDAV'
        assert len(list((root/'Downloads').iterdir())) == 1
        if 'tests/webdav.ts' in sys.argv[-1]:
            assert (root/'opened-uri').read_text() == os.environ['ZX_DAV'] + 'Documents/file%20name.txt'
            assert (root/'opened-urialternate').read_text() == (root/'opened-uri').read_text()
            assert (share/'uploaded.txt').read_text() == 'from WebDAV'
            assert not (share/'New folder').exists()
            assert (share/'Documents'/'file name.txt').read_text() == 'from WebDAV'
            assert len(list(share.iterdir())) == 2
    finally:
        loop.quit()
        thread.join()
