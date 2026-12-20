#pragma once
#include "device_admin.hpp"
namespace admin {
// Keep private data on its original handset, scoped to the current Android user and UID.
// Never extract an external archive as root.
inline std::string app_data(int op,const std::string &id,const std::string &pkg){
    if(!package(pkg)||pkg.starts_with('.')||pkg.ends_with('.')||pkg.find("..")!=pkg.npos)throw std::runtime_error("package");
    auto script="pkg="+adb::quote(pkg)+"; restore="+std::to_string(op==70)+R"sh(
set -eu
umask 077
u=$(am get-current-user)
case "$u" in ''|*[!0-9]*) exit 1;; esac
pm list packages -3 --user "$u" | grep -Fx "package:$pkg" >/dev/null
app=/data/user/$u/$pkg
[ -d "$app" ] && [ ! -L "$app" ] || exit 1
uid=$(stat -c %u "$app")
[ "$((uid % 100000))" -ge 10000 ] || exit 1
base=/data/local/dny-app-backups
[ ! -L "$base" ] || exit 1
mkdir -p "$base"
[ "$(stat -c %u "$base")" = 0 ] || exit 1
chmod 700 "$base"
base="$base/$u-$uid-$pkg"
mkdir -p "$base"
names="files databases shared_prefs"
if [ "$restore" = 1 ]; then
    src=$(cat "$base/latest")
    case "$src" in snapshot.????????) ;; *) exit 1;; esac
    [ -d "$base/$src" ] && [ ! -L "$base/$src" ] || exit 1
fi
am force-stop --user "$u" "$pkg"
cd "$base"
snap=$(mktemp -d snapshot.XXXXXXXX)
for n in $names; do
    [ ! -L "$app/$n" ] || exit 1
    if [ -e "$app/$n" ]; then
        [ -d "$app/$n" ] || exit 1
        cp -a "$app/$n" "$snap/$n"
    fi
done
has_data(){
    for n in $names;do
        if [ -d "$1/$n" ] && [ ! -L "$1/$n" ];then return 0;fi
    done
    return 1
}
if [ "$restore" = 1 ];then has_data "$src";else has_data "$snap";fi
if [ "$restore" = 0 ];then
    echo "$snap" > latest.new
    mv -f latest.new latest
    echo "$base/$snap"
    exit 0
fi
work=$(mktemp -d "$app/.dny-restore.XXXXXXXX")
mkdir "$work/old" "$work/new"
for n in $names;do
    if [ -d "$src/$n" ];then cp -a "$src/$n" "$work/new/$n";fi
done
rollback(){
    for n in $names; do
        if [ -e "$work/$n.changed" ] || [ -d "$work/old/$n" ];then
            if [ -d "$app/$n" ];then mv "$app/$n" "$work/new/$n" || :;fi
            if [ -d "$work/old/$n" ];then mv "$work/old/$n" "$app/$n" || :;fi
        fi
    done
}
trap rollback EXIT
for n in $names; do
    if [ -d "$app/$n" ];then mv "$app/$n" "$work/old/$n";fi
    touch "$work/$n.changed"
    if [ -d "$work/new/$n" ];then
        mv "$work/new/$n" "$app/$n"
        restorecon -RF "$app/$n"
    fi
done
if has_data "$snap";then
    echo "$snap" > latest.new
    mv -f latest.new latest
fi
trap - EXIT
rm -rf "$work"
echo "$base/$snap"
)sh";
    return adb::run({"-s",id,"shell","-T","su -c "+adb::quote(script)},nullptr,nullptr,300);
}
}
