"""Build Package Manager's Entware payload and native integration scripts."""
from pathlib import Path, PurePosixPath
import argparse
import gzip
import io
import tarfile

BASE = Path(__file__).resolve().parent
VERSION = '0.2-15'
POLICY = b'''<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="root">
    <allow own="com.humanware.app.package_manager"/>
    <allow send_destination="com.humanware.app.package_manager"/>
    <allow receive_sender="com.humanware.app.package_manager"/>
  </policy>
</busconfig>
'''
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
PREINST = b'''#!/bin/sh
set -eu
[ -z "${IPKG_INSTROOT:-${OPKG_INSTROOT:-}}" ] || exit 0
if [ -x /opt/lib/package-manager/integrate.sh ]; then
    /opt/lib/package-manager/integrate.sh remove
fi
'''
POSTINST = b'''#!/bin/sh
set -eu
[ -z "${IPKG_INSTROOT:-${OPKG_INSTROOT:-}}" ] || exit 0
/opt/lib/package-manager/integrate.sh install
# Keep an existing feed base. The selector writes configuration, not network data.
if [ -x /opt/bin/bread-target ]; then
    if [ -e /opt/etc/opkg/bread.conf ]; then
        /opt/bin/bread-target update || echo 'Package Manager: Bread feeds unchanged.' >&2
    else
        echo 'Package Manager: run bread-target update <verified-feed-base> to configure Bread.' >&2
    fi
fi
/opt/etc/init.d/S80package-manager start
'''
PRERM = b'''#!/bin/sh
set -eu
[ -z "${IPKG_INSTROOT:-${OPKG_INSTROOT:-}}" ] || exit 0
case "${1:-}" in upgrade) exit 0 ;; esac
/opt/lib/package-manager/integrate.sh remove
'''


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
        'opt/lib/package-manager/integrate.sh': ((BASE / 'source/integrate.sh').read_bytes().replace(b'\r\n', b'\n'), 0o755),
        'opt/lib/package-manager/legacy-integrate.sh': ((BASE / 'source/legacy-integrate.sh').read_bytes().replace(b'\r\n', b'\n'), 0o755),
        'opt/lib/package-manager/package-manager.conf': (POLICY, 0o644),
        'opt/etc/init.d/S80package-manager': (INIT, 0o755),
    }
    control = f'''Package: package-manager
Version: {VERSION}
Architecture: armv7-3.2
Section: admin
Reboot-Required: yes
Priority: optional
Maintainer: Braille unlocker contributors
Depends: bread-feeds, bread-app-runtime (>= 0.3-1), bread-menuext (>= 0.1-3)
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
    args = parser.parse_args()
    print(build_ipk(args.binary, args.output))
