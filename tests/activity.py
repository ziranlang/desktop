"""Native aggregate activity queries; only a private X server receives input."""
import argparse
import json
import os
from pathlib import Path
import select
import subprocess
import tempfile
import time

SDK = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--artifacts', type=Path, required=True)
args = parser.parse_args()
args.artifacts.mkdir(parents=True, exist_ok=True)
env = dict(os.environ, HARMONY_DESKTOP_RECOVERY='0')
for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY', 'DBUS_SESSION_BUS_ADDRESS'):
    env.pop(key, None)
image = args.artifacts.resolve() / 'desktop-activity'
subprocess.run([SDK / 'ziran', 'build', Path(__file__).with_name('activity.test.ts'),
                '--target', 'native', '-o', image], cwd=SDK, env=env, check=True)


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=10)


with tempfile.TemporaryDirectory(prefix='desktop-activity-') as temporary:
    env.update(HOME=temporary, XDG_DATA_HOME=temporary, XDG_CONFIG_HOME=temporary,
               XDG_CACHE_HOME=temporary, XDG_RUNTIME_DIR=temporary,
               XMODIFIERS='@im=none', XDG_SESSION_TYPE='x11')
    result = subprocess.run([image], env=dict(env, ZX_ACTIVITY_TEST_MODE='headless'),
                            capture_output=True, text=True, timeout=15)
    (args.artifacts / 'headless.log').write_text(result.stdout + result.stderr)
    assert result.returncode == 0, result.stderr
    print(result.stdout.strip(), flush=True)
    with subprocess.Popen(['Xvfb', '-displayfd', '1', '-screen', '0', '800x600x24',
                           '-nolisten', 'tcp'], env=env, stdout=subprocess.PIPE, text=True) as display:
        try:
            env['DISPLAY'] = ':' + str(int(display.stdout.readline()))
            # Prove this is session idle, not the application's focus/input.
            subprocess.run(['xdotool', 'mousemove', '37', '43'], env=env, check=True)
            time.sleep(1.3)
            with (args.artifacts / 'x11.log').open('wb') as log, subprocess.Popen(
                ['stdbuf', '-oL', image], env=dict(env, ZX_ACTIVITY_TEST_MODE='live'),
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as app:
                try:
                    pending, samples, passed = b'', 0, False
                    deadline = time.monotonic() + 15
                    while time.monotonic() < deadline and not passed:
                        if not select.select([app.stdout], [], [], .1)[0]:
                            continue
                        chunk = os.read(app.stdout.fileno(), 16384)
                        if not chunk:
                            break
                        log.write(chunk)
                        log.flush()
                        pending += chunk
                        while b'\n' in pending:
                            line, pending = pending.split(b'\n', 1)
                            if line.startswith(b'ACTIVITY '):
                                sample = json.loads(line[len(b'ACTIVITY '):])
                                samples += 1
                                if samples == 2:
                                    subprocess.run(['xdotool', 'mousemove', '53', '71'],
                                                   env=env, check=True)
                            elif line.startswith(b'PASS '):
                                passed = True
                                print(line.decode(), flush=True)
                    assert passed, 'X11 activity regression failed; see x11.log'
                    assert app.wait(timeout=10) == 0
                finally:
                    stop(app)
            result = subprocess.run([image], env=dict(env, ZX_ACTIVITY_TEST_MODE='wayland',
                                                     XDG_SESSION_TYPE='wayland'),
                                    capture_output=True, text=True, timeout=15)
            (args.artifacts / 'wayland.log').write_text(result.stdout + result.stderr)
            assert result.returncode == 0, result.stderr
            print(result.stdout.strip(), flush=True)
        finally:
            stop(display)
