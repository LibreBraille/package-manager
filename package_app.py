"""Build Package Manager's Entware payload and native integration scripts."""
from pathlib import Path, PurePosixPath
import argparse
import gzip
import io
import tarfile

BASE = Path(__file__).resolve().parent
VERSION = '0.3-3'
EXEC = '/opt/bin/bread-app-run /opt/lib/package-manager/package-manager --daemon'
INIT = b'''#!/bin/sh
# Entware boot hook. Offline package roots never execute this hook.
set -eu
case "${1:-start}" in
    start) /opt/bin/bread-app-run /opt/lib/package-manager/package-manager --daemon ;;
    stop) : ;; # A running opkg transaction must be allowed to finish.
    restart) "$0" start ;;
    *) echo 'Usage: S80package-manager {start|stop|restart}' >&2; exit 2 ;;
esac
'''
BREAD_MENU = '/opt/lib/bread-menuext/bread-menu'
APPS = '/opt/etc/bread-menu/apps.d'


def registry(activity, app_id, name, command, service, menu=True):
    """A bread-menu registration: bread-menu generates the launcher, policy and menu row.

    Without a menu entry (an app another app opens) it generates only the D-Bus policy.
    The program compiles in its activity number, so the registration names it."""
    lines = [f'id={activity}', f'app_id={app_id}', f'name={name}', f'exec={command}',
             *([f'menu={name}'] if menu else []), f'service={service}']
    return ''.join(line + '\n' for line in lines).encode()


def sync_menu(label, service, action, entry='menu entry'):
    """Run bread-menu for SERVICE; 3 means the read-only root defers it to boot."""
    return f'''status=0
/bin/sh {BREAD_MENU} sync --require {service} || status=$?
case "$status" in
    0) ;;
    3) echo '{label}: the root filesystem is read-only; the {entry} is {action} at the next boot.' >&2 ;;
    *) echo "{label}: menu registration failed (bread-menu exit $status)." >&2; exit 1 ;;
esac
'''.encode()


def remove_registry(label, service, filename, entry='menu entry'):
    """Prerm step: withdraw the registration and sync; restore it on failure."""
    return f'''conf={APPS}/{filename}
if [ -e "$conf" ] || [ -L "$conf" ]; then mv -f "$conf" "$conf.removing"; fi
status=0
/bin/sh {BREAD_MENU} sync --require {service} || status=$?
case "$status" in
    0|3)
        rm -f "$conf.removing"
        [ "$status" = 0 ] || echo '{label}: the root filesystem is read-only; the {entry} is removed at the next boot.' >&2 ;;
    *)
        if [ -e "$conf.removing" ] || [ -L "$conf.removing" ]; then mv -f "$conf.removing" "$conf"; fi
        echo "{label}: menu removal failed (bread-menu exit $status)." >&2
        exit 1 ;;
esac
'''.encode()


CONF = registry(1001, 'org.librebraille.PackageManager', 'package manager', EXEC, 'package_manager')
GUARD = b'''#!/bin/sh
set -eu
[ -z "${IPKG_INSTROOT:-${OPKG_INSTROOT:-}}" ] || exit 0
'''
# opkg takes over an unowned file the package ships, so an upgrade replaces
# the registration integrate.sh wrote; bread-menu adopts the files it generated.
PREINST = GUARD
POSTINST = GUARD + b'''# Old releases managed a stock launcher; take that out before registering.
legacy=/opt/var/lib/package-manager/integration
if [ -f "$legacy/installed" ] && [ ! -f "$legacy/activity" ]; then
    /bin/sh /opt/lib/package-manager/legacy-integrate.sh remove
fi
''' + sync_menu('Package Manager', 'package_manager', 'added') + b'''# Keep an existing feed base. The selector writes configuration, not network data.
if [ -x /opt/bin/bread-target ]; then
    if [ -e /opt/etc/opkg/bread.conf ]; then
        /opt/bin/bread-target update || echo 'Package Manager: Bread feeds unchanged.' >&2
    else
        echo 'Package Manager: run bread-target update <verified-feed-base> to configure Bread.' >&2
    fi
fi
/opt/etc/init.d/S80package-manager start
'''
PRERM = GUARD + b'''case "${1:-}" in upgrade) exit 0 ;; esac
''' + remove_registry('Package Manager', 'package_manager', 'package-manager.conf')


def archive(files):
    """Deterministic gzip tar; no source tree permissions or timestamps leak in."""
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode='w', format=tarfile.GNU_FORMAT) as tar:
        directories = {parent for name in files for parent in PurePosixPath(name).parents
                       if str(parent) != '.'}
        for directory in sorted(directories):
            info = tarfile.TarInfo('./' + str(directory) + '/')
            info.type, info.mode, info.mtime = tarfile.DIRTYPE, 0o755, 0
            info.uid = info.gid = 0
            info.uname = info.gname = ''
            tar.addfile(info)
        for name, (data, mode) in sorted(files.items()):
            info = tarfile.TarInfo('./' + str(PurePosixPath(name)))
            info.size, info.mode, info.mtime = len(data), mode, 0
            info.uid = info.gid = 0
            info.uname = info.gname = ''
            tar.addfile(info, io.BytesIO(data))
    return gzip.compress(output.getvalue(), compresslevel=9, mtime=0)


def build_ipk(binary, output):
    binary, output = Path(binary), Path(output)
    files = {
        'opt/lib/package-manager/package-manager': (binary.read_bytes(), 0o755),
        'opt/lib/package-manager/legacy-integrate.sh': ((BASE / 'source/legacy-integrate.sh').read_bytes().replace(b'\r\n', b'\n'), 0o755),
        'opt/etc/bread-menu/apps.d/package-manager.conf': (CONF, 0o644),
        'opt/etc/init.d/S80package-manager': (INIT, 0o755),
    }
    control = f'''Package: package-manager
Version: {VERSION}
Architecture: armv7-3.2
Section: admin
Reboot-Required: yes
Priority: optional
Maintainer: Braille unlocker contributors
Depends: bread-feeds, bread-app-runtime (>= 0.3-1), bread-menuext (>= 0.3-1)
Description: Native braille package browser for commercial Braille Reader 2.6 and NLS eReader 3.0.1/3.1.0.
Installed-Size: {sum(len(data) for data, _ in files.values())}
'''.encode()
    scripts = {'control': (control, 0o644), 'preinst': (PREINST, 0o755),
               'postinst': (POSTINST, 0o755), 'prerm': (PRERM, 0o755)}
    payload = archive({'debian-binary': (b'2.0\n', 0o644),
                       'control.tar.gz': (archive(scripts), 0o644),
                       'data.tar.gz': (archive(files), 0o644)})
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(payload)
    return output


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, default=BASE / 'bin/package-manager')
    parser.add_argument('--output', type=Path, default=BASE / f'dist/package-manager_{VERSION}_armv7-3.2.ipk')
    parser.add_argument('--print-version', action='store_true',
                        help='print the package version (compiled into package-manager --version) and exit')
    args = parser.parse_args()
    if args.print_version:
        print(VERSION)
    else:
        print(build_ipk(args.binary, args.output))
