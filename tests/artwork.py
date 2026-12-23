"""Check that icons and thumbnails have a pixel for each one of the display, at 100 to 200 %.

A private icon theme paints every size in a color of its own. The thumbnail's file has as many
pixels as the display gives it and changes between black and white with each, which any other
size would blend to gray.

Run: python3 modules/desktop/tests/artwork.py. Set ZIRAN_RUN to use another runner.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

SDK = Path(__file__).resolve().parents[3]
RUNNER = os.environ.get('ZIRAN_RUN', str(SDK / 'build/ziran-ui'))
# The theme's folders: size, scale and color.
ICONS = {(48, 1): 'ff0000', (60, 1): '00ff00', (72, 1): '0000ff', (48, 2): 'ff00ff',
         (96, 1): '808080'}
# The display's DPI: the pixels of 48 units and the icon for them.
EXPECTED = {96: (48, (48, 1)), 120: (60, (60, 1)), 144: (72, (72, 1)), 192: (96, (48, 2))}
CLEARED = ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY', 'DBUS_SESSION_BUS_ADDRESS', 'GDK_SCALE',
           'GDK_DPI_SCALE', 'GTK_THEME')
env = {key: value for key, value in os.environ.items() if key not in CLEARED}


def theme(data):
    root = data / 'icons/hicolor'
    names = {key: f'{key[0]}x{key[0]}@{key[1]}/mimetypes' for key in ICONS}
    index = '[Icon Theme]\nName=Test\nComment=Test\nDirectories=' + ','.join(names.values()) + '\n'
    for key, name in names.items():
        size, scale = key
        (root / name).mkdir(parents=True)
        subprocess.run(['convert', '-size', f'{size * scale}x{size * scale}',
                        f'xc:#{ICONS[key]}', f'PNG32:{root / name}/image-png.png'], check=True)
        index += f'\n[{name}]\nSize={size}\nScale={scale}\nType=Fixed\n'
    (root / 'index.theme').write_text(index)


def pixels(path):
    raw = subprocess.run(['convert', path, '-depth', '8', 'rgb:-'], check=True,
                         capture_output=True).stdout
    return [raw[at:at + 3].hex() for at in range(0, len(raw), 3)]


def check(image, directory, dpi):
    side, icon = EXPECTED[dpi]
    files = directory / 'files'
    row = b''.join(bytes([0 if x % 2 else 255]) * 3 for x in range(side))
    subprocess.run(['convert', '-size', f'{side}x{side}', '-depth', '8', 'rgb:-',
                    f'PNG24:{files}/stripes.png'], input=row * side, check=True)
    subprocess.run(['xrdb', '-merge', '-'], input=f'Xft.dpi: {dpi}\n', text=True, env=env,
                   check=True)
    shot = directory / f'{dpi}.png'
    wanted = [ICONS[icon]] * side + ['000000' if x % 2 else 'ffffff' for x in range(side)]
    log = directory / 'log'
    process = subprocess.Popen([RUNNER, image], env=env, stdout=log.open('w'),
                               stderr=subprocess.STDOUT)
    try:
        end, seen = time.monotonic() + 30, []
        while time.monotonic() < end:
            assert process.poll() is None, log.read_text()[-2000:]
            found = subprocess.run(['xdotool', 'search', '--onlyvisible', '--name', 'Artwork'],
                                   env=env, text=True, capture_output=True).stdout.split()
            if found and subprocess.run(['import', '-window', found[-1], shot], env=env,
                                        capture_output=True).returncode == 0:
                seen = pixels(shot)
                if len(seen) == 2 * side * side and seen == wanted * side:
                    print(f'PASS {dpi} DPI: icon {icon[0]} at {icon[1]}, thumbnail {side} pixels')
                    return
            time.sleep(0.1)
        colors = {color: seen.count(color) for color in set(seen)}
        raise AssertionError(f'{dpi} DPI: {len(seen)} pixels, {dict(list(colors.items())[:6])}\n'
                             + log.read_text()[-1000:])
    finally:
        process.terminate()
        process.wait(timeout=10)


def main():
    with tempfile.TemporaryDirectory(prefix='artwork-') as name:
        directory = Path(name)
        for part in ('files', 'data', 'config', 'cache', 'run'):
            (directory / part).mkdir(mode=0o700)
        theme(directory / 'data')
        (directory / 'config/gtk-3.0').mkdir()
        (directory / 'config/gtk-3.0/settings.ini').write_text(
            '[Settings]\ngtk-icon-theme-name=hicolor\n')
        env.update(HARMONY_DESKTOP_RECOVERY='0', XMODIFIERS='@im=none', XDG_SESSION_TYPE='x11',
                   HOME=name, XDG_DATA_HOME=f'{name}/data', XDG_CONFIG_HOME=f'{name}/config',
                   XDG_CACHE_HOME=f'{name}/cache', XDG_RUNTIME_DIR=f'{name}/run',
                   GSETTINGS_BACKEND='memory', ZIRAN_ROOT=str(SDK),
                   ZX_NAMESPACE_ROOT=f'{name}/files')
        image = f'{name}/artwork.zx'
        subprocess.run([SDK / 'build/ziran-compile', 'build',
                        Path(__file__).with_name('artwork.tsx'), '--target', 'zx', '-o', image],
                       cwd=SDK, env=env, check=True, stdout=subprocess.DEVNULL)
        server = subprocess.Popen(['Xvfb', '-displayfd', '1', '-screen', '0', '400x300x24',
                                   '-nolisten', 'tcp', '-noreset'], env=env,
                                  stdout=subprocess.PIPE, text=True)
        try:
            env['DISPLAY'] = ':' + str(int(server.stdout.readline()))
            for dpi in EXPECTED:
                check(image, directory, dpi)
        finally:
            server.terminate()
            server.wait(timeout=10)


if __name__ == '__main__':
    sys.exit(main())
