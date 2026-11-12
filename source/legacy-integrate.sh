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
# The firmware maps each activity to a fixed launcher name; runtime.c holds the
# same table. Other apps (such as the unlocker's development tools) may already
# hold a slot, so a fresh install takes the first free one.
slot() {
    case "$1" in
        wiki) app_id=com.humanware.wiki ;;
        InternetRadio) app_id=com.humanware.internet_radio ;;
        TuneinRadio) app_id=com.humanware.tunein_radio ;;
        notes) app_id=com.humanware.notes ;;
        BrailleTranslator) app_id=com.humanware.braille_translator ;;
        podcasts) app_id=com.humanware.podcasts ;;
        eole) app_id=com.humanware.eole ;;
        *) return 1 ;;
    esac
    launcher=$1
}
slot_free() {
    for directory in bin sbin usr/bin usr/sbin; do
        [ ! -e "$root/$directory/$launcher" ] && [ ! -L "$root/$directory/$launcher" ] || return 1
    done
    for name in appmenu.xml userprofile/appmenu.xml; do
        [ -f "$root/mnt/profile/$name" ] || continue
        if awk -v model="$model" -v id="$app_id" '
            /<product[ \t]+id=/ { selected = index($0, "id=\"" model "\"") != 0 }
            selected && index($0, "id=\"" id "\"") { occupied=1 }
            /<\/product>/ { selected=0 }
            END { exit !occupied }
        ' "$root/mnt/profile/$name"; then return 1; fi
    done
}
managed=0
runtime=commercial-2.6
slot wiki
menu_version=0.60
if [ -f "$state/installed" ]; then
    managed=1
    # Version 0.1-1 recorded only a model and always managed wiki.
    if [ -e "$state/runtime" ] || [ -e "$state/launcher" ] || [ -e "$state/menu_version" ]; then
        [ -f "$state/runtime" ] && [ -f "$state/launcher" ] && [ -f "$state/menu_version" ] || fail 'incomplete runtime tracking data'
        runtime=$(cat "$state/runtime")
        menu_version=$(cat "$state/menu_version")
        case "$runtime/$menu_version" in
            commercial-2.6/0.60|nls-3.0.1/0.44) ;;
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
    model=$("$root/usr/sbin/readEeprom" -m 2>/dev/null) || fail 'cannot read hardware model'
    case "$product/$version" in
        Braille_Reader/2.6.0_build5120)
            runtime=commercial-2.6; menu_version=0.60
            candidates='wiki InternetRadio TuneinRadio notes BrailleTranslator podcasts eole'
            case "$model" in _APHBT20|_APHQT40|_HWBT20|_HWQT40|_NLSBR20|_HWBI20|_HWBI40) ;; *) fail 'unrecognized hardware model' ;; esac ;;
        NLS_eReader/3.0.1_build3486)
            [ "$model" = _NLSBR20 ] || fail 'stock NLS 3.0.1 requires model _NLSBR20'
            runtime=nls-3.0.1; menu_version=0.44
            candidates='TuneinRadio wiki InternetRadio notes BrailleTranslator podcasts eole' ;;
        *) fail 'requires commercial Braille Reader 2.6.0 build 5120 or NLS eReader 3.0.1 build 3486' ;;
    esac
    if [ "$managed" = 1 ]; then
        [ "$recorded_runtime" = "$runtime" ] || fail 'runtime changed; remove old integration first'
        [ "$(cat "$state/model")" = "$model" ] || fail 'hardware model changed; remove old integration first'
        slot "$recorded_launcher"
    else
        found=0
        for candidate in $candidates; do
            slot "$candidate"
            if slot_free; then found=1; break; fi
        done
        [ "$found" = 1 ] || fail 'no free launcher slot; existing applications preserved'
    fi
else
    [ "$managed" = 1 ] || exit 0
fi
entry="<app id=\"$app_id\" xml=\"package_manager.xml\" name=\"package manager\" locName=\"package manager\" active=\"true\" optional=\"true\" switchToOnBoot=\"false\" bootFlags=\"3\"/>"
managed_files="usr/bin/$launcher mnt/profile/appsConfigs/package_manager.xml etc/dbus-1/system.d/package-manager.conf"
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
            [ -f "$root/$relative" ] && cmp -s "$root/$relative" "$state/managed.$number" || fail "managed file changed: $relative"
        else
            [ ! -e "$root/$relative" ] || fail "launcher namespace occupied: $relative"
        fi
    done
    [ -f "$root/mnt/profile/appmenu.xml" ] || fail 'root menu is missing'
    for number in 4 5; do
        source=$root/mnt/profile/appmenu.xml
        if [ "$number" = 5 ] && [ -f "$root/mnt/profile/userprofile/appmenu.xml" ]; then source=$root/mnt/profile/userprofile/appmenu.xml; fi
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
else
    [ "$managed" = 1 ] || { finished=1; exit 0; }
    for number in 4 5; do
        case "$number" in 4) relative=mnt/profile/appmenu.xml ;; 5) relative=mnt/profile/userprofile/appmenu.xml ;; esac
        if [ -f "$root/$relative" ]; then
            awk -v entry="$entry" '$0 != entry { print }' "$root/$relative" >"$stage/new.$number"
            # A user menu synthesized at install is removed only if it has no later edits.
            if [ "$number" = 5 ] && [ -f "$state/absent.5" ] && cmp -s "$stage/new.5" "$state/original.4"; then rm "$stage/new.5"; fi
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
        [ -f "$state/removed" ] && [ -f "$state/model" ] && [ -f "$state/managed.1" ] && [ -f "$state/managed.2" ] && [ -f "$state/managed.3" ] \
            || fail 'unrecognized integration tracking data'
    fi
    mkdir -p "${state%/*}"
    pending=$(mktemp -d "${state%/*}/.integration.XXXXXX")
    number=0
    for relative in $paths; do
        number=$((number+1))
        if [ -f "$stage/before/$number" ]; then cp -p "$stage/before/$number" "$pending/original.$number"; else : >"$pending/absent.$number"; fi
    done
    for number in 1 2 3; do cp "$stage/new.$number" "$pending/managed.$number"; done
    printf '%s\n' "$model" >"$pending/model"
    printf '%s\n' "$runtime" >"$pending/runtime"
    printf '%s\n' "$launcher" >"$pending/launcher"
    printf '%s\n' "$menu_version" >"$pending/menu_version"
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
        case "$number" in 1) chmod 755 "$target.package-manager.$$" ;; 4|5) chmod 600 "$target.package-manager.$$" ;; *) chmod 644 "$target.package-manager.$$" ;; esac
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
    if [ -x /usr/bin/monit ]; then /usr/bin/monit restart appmenu || :; fi
fi
