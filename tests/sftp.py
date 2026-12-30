"""Run one client against OpenSSH and GVfs in a loopback-only network namespace."""
import os
from pathlib import Path
import pwd
import socket
import subprocess
import sys
import tempfile
import time
from desktop_workers import supervise_workers

if [name for _, name in socket.if_nameindex()] != ['lo']:
    raise RuntimeError('Use tests/sftp.sh to isolate the network')
# sshd checks every ancestor of the authorization file up to the account home.
# Keep that file under a private directory there, away from shared /tmp.
account = pwd.getpwuid(os.getuid())
with (tempfile.TemporaryDirectory() as work,
      tempfile.TemporaryDirectory(dir=account.pw_dir, prefix='.sftp-test-') as auth,
      supervise_workers()):
    home = Path(work)
    share = home / 'share'
    share.mkdir()
    (home / "runtime").mkdir(mode=0o700)
    # Keep Unix socket paths short even when TMPDIR is deeply nested.
    runtime = os.open(home / "runtime", os.O_DIRECTORY)
    runtime_path = f"/proc/{os.getpid()}/fd/{runtime}"
    (share / 'document.txt').write_text('Document')
    (share / 'document.txt').chmod(0o640)
    (share / 'shortcut').symlink_to('document.txt')
    for key in ('host', 'client'):
        subprocess.run(['ssh-keygen', '-q', '-t', 'ed25519', '-N', '', '-f', home / key], check=True)
    port = 2222
    user = account.pw_name
    authorized = Path(auth) / "authorized_keys"
    authorized.write_bytes((home / "client.pub").read_bytes())
    (home / 'known_hosts').write_text(f'[127.0.0.1]:{port} ' + (home / 'host.pub').read_text())
    (home / 'config').write_text(f'''Host *
    BatchMode yes
    IdentityAgent none
    IdentitiesOnly yes
    IdentityFile {home}/client
    UserKnownHostsFile {home}/known_hosts
    StrictHostKeyChecking yes
    GlobalKnownHostsFile none
''')
    # GVfs invokes OpenSSH by name. Keep the client's keys and trust store private.
    (home / 'ssh').write_text('#!/bin/sh\nexec /usr/bin/ssh -F "$HOME/config" "$@"\n')
    (home / 'ssh').chmod(0o700)
    (home / 'sshd_config').write_text(f'''ListenAddress 127.0.0.1
Port {port}
PidFile {home}/server.pid
HostKey {home}/host
AuthorizedKeysFile "{authorized}"
AuthenticationMethods publickey
AllowUsers {user}
DisableForwarding yes
PermitTTY no
Subsystem sftp internal-sftp
ForceCommand internal-sftp -d {share}
''')
    os.environ.update(HOME=work, XDG_RUNTIME_DIR=runtime_path, PATH=work+':'+os.environ['PATH'], XDG_DATA_HOME=work+'/data',
                      XDG_CONFIG_HOME=work+'/settings', XDG_CACHE_HOME=work+'/cache',
                      XDG_STATE_HOME=work+'/state', ZX_NAMESPACE_ROOT='/',
                      ZX_SFTP=f'sftp://127.0.0.1:{port}{share}/')
    with subprocess.Popen(['/usr/sbin/sshd', '-D', '-e', '-f', home / 'sshd_config']) as server:
        try:
            for _ in range(100):
                if server.poll() is not None:
                    raise RuntimeError('SFTP server failed')
                if (home / 'server.pid').exists():
                    break
                time.sleep(.02)
            else:
                raise RuntimeError('SFTP server did not start')
            subprocess.run(['dbus-run-session', '--', 'timeout', '90', *sys.argv[1:]], check=True)
        finally:
            server.terminate()
            os.close(runtime)
