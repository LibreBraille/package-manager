#!/bin/sh
# Guarded native launcher integration. ROOT is only for disposable host tests.
set -eu
set -f
PATH=/opt/bin:/opt/sbin:/usr/sbin:/usr/bin:/sbin:/bin
export PATH
command=${1:-}
root=${2:-}
live=0
[ -n "$root" ] || live=1
case "$command" in install|remove) ;; *) echo 'Usage: integrate.sh {install|remove} [ROOT]' >&2; exit 2 ;; esac
if [ -n "$root" ]; then
    case "$root" in /*) ;; *) echo 'Package Manager: ROOT must be absolute.' >&2; exit 1 ;; esac
    root=$(cd "$root" && pwd -P)
    [ "$root" != / ] || root=
fi
state=$root/opt/var/lib/package-manager/integration
fail() { echo "Package Manager: $*" >&2; exit 1; }
safe_opt_anchor() {
    # The bootstrap provisions exactly this anchor with UID 0 on real readers.
    [ -L "$root/opt" ] || return 1
    [ "$(readlink "$root/opt")" = "$root/mnt/user/privatedata/entware" ] || return 1
    anchor_uid=0
    [ -z "$root" ] || anchor_uid=$(id -u)
    [ "$(LC_ALL=C ls -nd "$root/opt" | awk 'NR == 1 {print $3}')" = "$anchor_uid" ] || return 1
    for anchor_relative in mnt mnt/user mnt/user/privatedata mnt/user/privatedata/entware; do
        [ ! -L "$root/$anchor_relative" ] && [ -d "$root/$anchor_relative" ] || return 1
        [ "$(LC_ALL=C ls -nd "$root/$anchor_relative" | awk 'NR == 1 {print $3}')" = "$anchor_uid" ] || return 1
    done
}
safe_parent() {
    [ ! -L "$root/$1" ] || { [ "$1" = opt ] && safe_opt_anchor; }
}
[ ! -L "$state" ] || fail 'integration state directory is a symlink'
for relative in opt opt/var opt/var/lib opt/var/lib/package-manager; do
    safe_parent "$relative" || fail "refusing integration path symlink: $root/$relative"
done
# Dedicated menuext ID. The patch ABI retains the original menutest namespace.
# Never borrow a firmware launcher or silently select an occupied activity.
slot() {
    [ "$1" = bread-package-manager ] || return 1
    launcher=$1
    app_id=org.bread.menutest.1001
}
slot bread-package-manager
if [ "$command" = install ]; then
    [ -f "$root/opt/lib/bread-menuext/bread-menuext.so" ] && [ -f "$root/etc/init.d/S61bread-menuext" ] \
        || fail 'bread-menuext is not installed'
    set +f
    for registry in "$root/opt/etc/bread-menu/apps.d/"*.conf "$root/etc/bread-menu/apps.d/"*.conf; do
        [ -e "$registry" ] || [ -L "$registry" ] || continue
        [ "$registry" = "$root/opt/etc/bread-menu/apps.d/package-manager.conf" ] && continue
        [ ! -L "$registry" ] && [ -f "$registry" ] || fail 'unsafe menu registry'
        ! grep -Eq '^(id=0*1001|app_id=org[.]bread[.]menutest[.]1001)$' "$registry" \
            || fail 'menu extension activity 1001 is occupied'
    done
    set -f
fi
# Old releases manage a stock launcher. Apply the frozen integration rules
# before switching formats; interrupted migration can be retried.
if [ -f "$state/installed" ] && [ ! -f "$state/activity" ]; then
    legacy=$(dirname "$0")/legacy-integrate.sh
    [ -f "$legacy" ] || fail 'legacy integration cleanup is missing'
    if [ "$command" = install ]; then
        for number in 1 2 3; do
            [ -f "$state/managed.$number" ] || fail 'incomplete legacy tracking data'
        done
    fi
    /bin/sh "$legacy" remove ${root:+"$root"}
    [ "$command" = install ] || exit 0
fi
managed=0
runtime=commercial-2.6
slot bread-package-manager
menu_version=0.60
if [ -f "$state/installed" ]; then
    managed=1
    # The extension state always records its exact firmware and launcher.
    if [ -e "$state/runtime" ] || [ -e "$state/launcher" ] || [ -e "$state/menu_version" ]; then
        [ -f "$state/runtime" ] && [ -f "$state/launcher" ] && [ -f "$state/menu_version" ] || fail 'incomplete runtime tracking data'
        runtime=$(cat "$state/runtime")
        menu_version=$(cat "$state/menu_version")
        case "$runtime/$menu_version" in
            commercial-2.6/0.60|nls-3.0.1/0.44|nls-3.1/*) ;;
            *) fail 'unrecognized runtime tracking data' ;;
        esac
        slot "$(cat "$state/launcher")" || fail 'unrecognized runtime tracking data'
    fi
fi
recorded_launcher=$launcher
if [ "$command" = install ]; then
    recorded_runtime=$runtime
    product= version=
    [ -r "$root/etc/sw-versions" ] || fail 'cannot read firmware version'
    read -r product version rest <"$root/etc/sw-versions" || :
    # The unlock records the confirmed model in the installed system. Prefer it:
    # recovery must never query the EEPROM, and a live system gets the same value.
    # Without a valid record, ask the hardware as before.
    model=
    if [ -f "$root/etc/ssh-unlock-model" ] && [ ! -L "$root/etc/ssh-unlock-model" ]; then
        read -r model <"$root/etc/ssh-unlock-model" || :
    fi
    case "$model" in _[A-Z0-9]*) case "$model" in *[!A-Z0-9_]*) model= ;; esac ;; *) model= ;; esac
    [ -n "$model" ] || model=$("$root/usr/sbin/readEeprom" -m 2>/dev/null) || fail 'cannot read hardware model'
    case "$product/$version" in
        Braille_Reader/2.6.0_build5120)
            runtime=commercial-2.6; menu_version=0.60
            case "$model" in _APHBT20|_APHQT40|_HWBT20|_HWQT40|_NLSBR20|_HWBI20|_HWBI40) ;; *) fail 'unrecognized hardware model' ;; esac ;;
        NLS_eReader/3.0.1_build3486)
            [ "$model" = _NLSBR20 ] || fail 'stock NLS 3.0.1 requires model _NLSBR20'
            runtime=nls-3.0.1; menu_version=0.44
            ;;
        NLS_eReader/3.1.0_build4432)
            [ "$model" = _NLSBR20 ] || fail 'stock NLS 3.1 requires model _NLSBR20'
            runtime=nls-3.1
            menu_version=$(sed -n 's/^<version>\([^<]*\)<\/version>$/\1/p' "$root/mnt/profile/appmenu.xml")
            case "$menu_version" in ''|*[!0-9.]*) fail 'unsupported menu version' ;; esac
            ;;
        *) fail 'requires commercial Braille Reader 2.6.0 build 5120 or NLS eReader 3.0.1 build 3486' ;;
    esac
    if [ "$managed" = 1 ]; then
        [ "$recorded_runtime" = "$runtime" ] || fail 'runtime changed; remove old integration first'
        [ "$(cat "$state/model")" = "$model" ] || fail 'hardware model changed; remove old integration first'
        slot "$recorded_launcher"
    fi
    # A fresh extension install manages only its dedicated launcher namespace.
    if [ "$managed" = 0 ]; then slot bread-package-manager; fi
else
    [ "$managed" = 1 ] || exit 0
fi
entry="<app id=\"$app_id\" xml=\"package_manager.xml\" name=\"package manager\" locName=\"package manager\" active=\"true\" optional=\"true\" switchToOnBoot=\"false\" bootFlags=\"3\"/>"
managed_files="usr/bin/$launcher mnt/profile/appsConfigs/package_manager.xml etc/dbus-1/system.d/package-manager.conf opt/etc/bread-menu/apps.d/package-manager.conf"
paths="$managed_files mnt/profile/appmenu.xml mnt/profile/userprofile/appmenu.xml"
stage=$(mktemp -d /tmp/package-manager.XXXXXX)
changed=0
finished=0
pending=
history=
restore_failed=0

restore() {
    set +e
    number=0
    for relative in $paths; do
        number=$((number+1))
        target=$root/$relative
        if [ -f "$stage/before/$number" ]; then
            cp -p "$stage/before/$number" "$target.package-manager.$$" && mv -f "$target.package-manager.$$" "$target" \
                || { restore_failed=1; echo "Package Manager: rollback failed for $target; retained backup at $stage" >&2; }
        else
            rm -f "$target" || :
        fi
    done
}
cleanup() {
    status=$?
    set +e
    trap - 0 HUP INT TERM
    if [ "$changed" = 1 ] && [ "$finished" != 1 ]; then restore; fi
    if [ -n "$history" ] && [ "$finished" != 1 ] && [ ! -e "$state" ]; then mv "$history" "$state"; fi
    if [ "$changed" = 1 ]; then
        for relative in $paths; do rm -f "$root/$relative.package-manager.$$"; done
    fi
    [ -z "$pending" ] || rm -rf "$pending"
    [ "$restore_failed" = 1 ] || rm -rf "$stage"
    exit "$status"
}
trap cleanup 0
trap 'exit 1' HUP INT TERM

# A symlink must never turn a private test root or an occupied launcher into a write elsewhere.
for relative in $paths; do
    target=$root/$relative
    [ ! -e "$target.package-manager.$$" ] && [ ! -L "$target.package-manager.$$" ] || fail "stale integration temporary file: $target"
    [ ! -L "$target" ] || fail "refusing symlink: $target"
    [ ! -e "$target" ] || [ -f "$target" ] || fail "not a regular file: $target"
    parent=${relative%/*}
    while [ "$parent" != . ] && [ -n "$parent" ]; do
        safe_parent "$parent" || fail "refusing symlink directory: $root/$parent"
        [ ! -e "$root/$parent" ] || [ -d "$root/$parent" ] || fail "not a directory: $root/$parent"
        case "$parent" in */*) parent=${parent%/*} ;; *) break ;; esac
    done
done
[ ! -L "$state" ] || fail 'integration state directory is a symlink'
if [ -n "$root" ]; then
    for relative in opt opt/var opt/var/lib opt/var/lib/package-manager; do
        safe_parent "$relative" || fail "refusing test-root symlink: $root/$relative"
    done
fi

cat >"$stage/wrapper" <<'EOF'
#!/bin/sh
exec /opt/bin/bread-app-run /opt/lib/package-manager/package-manager --daemon
EOF
cat >"$stage/config" <<EOF
<version>$menu_version</version>
<app id="$app_id"><type>app</type><exec>$launcher</exec></app>
EOF
if [ "$managed" = 1 ]; then
    cmp -s "$stage/config" "$state/managed.2" || fail 'runtime tracking does not match recorded app configuration'
fi
cat >"$stage/policy" <<'EOF'
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="root">
    <allow own="com.humanware.app.package_manager"/>
    <allow send_destination="com.humanware.app.package_manager"/>
    <allow receive_sender="com.humanware.app.package_manager"/>
  </policy>
</busconfig>
EOF

if [ "$command" = install ]; then
    number=0
    for relative in $managed_files; do
        number=$((number+1))
        if [ "$managed" = 1 ]; then
            [ -f "$state/managed.$number" ] || fail "missing tracking record: $relative"
            # A firmware reflash replaces system files but keeps the private
            # tracking record. Recreate absent files; never overwrite edits.
            if [ -e "$root/$relative" ]; then
                cmp -s "$root/$relative" "$state/managed.$number" || fail "managed file changed: $relative"
            fi
        else
            [ ! -e "$root/$relative" ] || fail "launcher namespace occupied: $relative"
        fi
    done
    [ -f "$root/mnt/profile/appmenu.xml" ] || fail 'root menu is missing'
    for number in 5 6; do
        source=$root/mnt/profile/appmenu.xml
        if [ "$number" = 6 ] && [ -f "$root/mnt/profile/userprofile/appmenu.xml" ]; then source=$root/mnt/profile/userprofile/appmenu.xml; fi
        # Restrict the accepted serialization so no partial XML rewrite is possible.
        present=$(grep -Fxc "$entry" "$source" || :)
        awk -v model="$model" -v entry="$entry" -v app_id="$app_id" -v menu_version="$menu_version" -v managed="$managed" -v present="$present" '
        BEGIN { inproduct=0; selected=0; versions=0; opened=0; closed=0; found=0; clocks=0; ours=0; bad=0 }
        /<version>/ { value=$0; gsub(/^[ \t]*<version>|<\/version>[ \t]*$/, "", value); if (value!=menu_version) bad=1; versions++ }
        /<appmenu>/ { if ($0 !~ /^[ \t]*<appmenu>[ \t]*$/) bad=1; opened++ }
        /<\/appmenu>/ { if ($0 !~ /^[ \t]*<\/appmenu>[ \t]*$/) bad=1; closed++ }
        /<product/ {
            if (inproduct || $0 !~ /^[ \t]*<product id="[A-Za-z0-9_]+">[ \t]*$/) bad=1;
            inproduct=1; selected=($0 ~ ("id=\"" model "\"")); if(selected)found++;
        }
        /<app[ \t]/ { if (selected && $0 !~ /^[ \t]*<app [^<>]*\/>[ \t]*(<!--[ \t]*nls-editor:(Keypad|Keybrf)[ \t]*-->[ \t]*)?$/) bad=1 }
        selected && index($0, "id=\"" app_id "\"") { if ($0!=entry || !managed) bad=1; ours++ }
        selected && /<app id="com[.]humanware[.]clock"/ {
            clocks++;
            if (!present) print entry;
        }
        { print }
        /<\/product>/ { if (!inproduct || $0 !~ /^[ \t]*<\/product>[ \t]*$/) bad=1; inproduct=0;selected=0 }
        END { if(bad || versions!=1 || opened!=1 || closed!=1 || found!=1 || clocks!=1 || ours>1 || inproduct)exit 1 }
        ' "$source" >"$stage/new.$number" || fail "unsupported or occupied menu: $source"
    done
    cp "$stage/wrapper" "$stage/new.1"
    cp "$stage/config" "$stage/new.2"
    cp "$stage/policy" "$stage/new.3"
    printf 'id=1001\napp_id=%s\nname=package manager\nexec=/opt/bin/bread-app-run /opt/lib/package-manager/package-manager --daemon\n' "$app_id" >"$stage/new.4"
else
    [ "$managed" = 1 ] || { finished=1; exit 0; }
    for number in 5 6; do
        case "$number" in 5) relative=mnt/profile/appmenu.xml ;; 6) relative=mnt/profile/userprofile/appmenu.xml ;; esac
        if [ -f "$root/$relative" ]; then
            awk -v entry="$entry" '$0 != entry { print }' "$root/$relative" >"$stage/new.$number"
            # A user menu synthesized at install is removed only if it has no later edits:
            # it still matches the root menu, as installed or as it is after this removal
            # (another package may have added its own entry to both since).
            if [ "$number" = 6 ] && [ -f "$state/absent.6" ] && { cmp -s "$stage/new.6" "$state/original.5" \
                || { [ -f "$stage/new.5" ] && cmp -s "$stage/new.6" "$stage/new.5"; }; }; then rm "$stage/new.6"; fi
        fi
    done
    number=0
    for relative in $managed_files; do
        number=$((number+1))
        if [ -f "$root/$relative" ] && ! cmp -s "$root/$relative" "$state/managed.$number"; then
            cp -p "$root/$relative" "$stage/new.$number"
            echo "Package Manager: preserving changed file: $relative" >&2
        fi
    done
fi

# All guards have completed. Snapshot the current files before the first write.
if [ "$live" = 1 ]; then
    options=$(awk '$2 == "/" {print $4}' /proc/mounts)
    case ",$options," in *,ro,*) fail 'root filesystem is read-only; remount it read-write before integration' ;; esac
fi
mkdir "$stage/before"
number=0
for relative in $paths; do
    number=$((number+1))
    if [ -f "$root/$relative" ]; then cp -p "$root/$relative" "$stage/before/$number"; fi
done
if [ "$command" = install ] && [ "$managed" = 0 ]; then
    if [ -e "$state" ]; then
        [ -d "$state" ] && [ ! -L "$state/removed" ] && [ -f "$state/removed" ] \
            && [ ! -L "$state/model" ] && [ -f "$state/model" ] && [ "$(cat "$state/model")" = "$model" ] \
            || fail 'unrecognized integration tracking data'
    fi
    mkdir -p "${state%/*}"
    pending=$(mktemp -d "${state%/*}/.integration.XXXXXX")
    number=0
    for relative in $paths; do
        number=$((number+1))
        if [ -f "$stage/before/$number" ]; then cp -p "$stage/before/$number" "$pending/original.$number"; else : >"$pending/absent.$number"; fi
    done
    for number in 1 2 3 4; do cp "$stage/new.$number" "$pending/managed.$number"; done
    printf '%s\n' "$model" >"$pending/model"
    printf '%s\n' "$runtime" >"$pending/runtime"
    printf '%s\n' "$launcher" >"$pending/launcher"
    printf '%s\n' "$menu_version" >"$pending/menu_version"
    printf "1001\n" >"$pending/activity"
    : >"$pending/installed"
fi
changed=1
number=0
for relative in $paths; do
    number=$((number+1)); target=$root/$relative
    if [ -f "$stage/new.$number" ]; then
        # Avoid touching a preserved user edit or an already-correct upgrade file.
        if [ -f "$target" ] && cmp -s "$target" "$stage/new.$number"; then continue; fi
        mkdir -p "${target%/*}"
        cp "$stage/new.$number" "$target.package-manager.$$"
        case "$number" in 1) chmod 755 "$target.package-manager.$$" ;; 5|6) chmod 600 "$target.package-manager.$$" ;; *) chmod 644 "$target.package-manager.$$" ;; esac
        mv -f "$target.package-manager.$$" "$target"
    else
        rm -f "$target"
    fi
done
if [ -n "$pending" ]; then
    if [ -e "$state" ]; then
        history=${state%/*}/integration.previous.$$
        [ ! -e "$history" ] && [ ! -L "$history" ] || fail 'previous tracking backup already exists'
        mv "$state" "$history"
    fi
    mv "$pending" "$state"; pending=
fi
if [ "$command" = remove ]; then mv "$state/installed" "$state/removed"; fi
finished=1
if [ "$live" = 1 ]; then
    if command -v dbus-send >/dev/null 2>&1; then
        dbus-send --system --type=method_call --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ReloadConfig || :
    fi
    echo 'Package Manager menu changes take effect after a reboot.'
fi
