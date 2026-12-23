#!/bin/sh
# O gancho com um apt-get de verdade, sobre uma raiz Btrfs de teste. Requer root.
set -eu
[ "$(id -u)" = 0 ] || { echo "Execute como root"; exit 1; }
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d /tmp/agbara-apt.XXXXXX)
PKG=agbara-teste-hook
cleanup() {
    dpkg --purge $PKG >/dev/null 2>&1 || true
    for m in "$T/sys" "$T/top"; do umount "$m" 2>/dev/null || true; done
    rm -rf "$T"
}
trap cleanup EXIT
cc -std=c17 -D_DEFAULT_SOURCE -DAGBARA_TESTING -Wall -Wextra $(pkg-config --cflags glib-2.0) \
   "$SRC"/src/helper*.c "$SRC/src/boot.c" "$SRC/src/common.c" \
   -o "$T/helper" $(pkg-config --libs glib-2.0) -lbtrfsutil
truncate -s 600M "$T/d.img"; mkfs.btrfs -q "$T/d.img"
mkdir -p "$T/top" "$T/sys" "$T/pkg/DEBIAN"
mount -o loop "$T/d.img" "$T/top"
btrfs -q subvolume create "$T/top/@"
DEV=$(findmnt -no SOURCE "$T/top")
mount -o subvol=@ "$DEV" "$T/sys"
mkdir -p "$T/sys/etc" "$T/sys/proc"
echo "rootflags=subvol=@" > "$T/sys/proc/cmdline"
conf() { printf '[auto]\nenabled=%s\nkeep=%s\nmin_interval=%s\nmin_free=%s\n' "$@" > "$T/sys/etc/agbara-snapshots.conf"; }
printf 'Package: %s\nVersion: 1\nArchitecture: all\nMaintainer: teste <t@t>\nDescription: teste\n' $PKG > "$T/pkg/DEBIAN/control"
chmod 755 "$T" "$T/pkg" "$T/pkg/DEBIAN"
dpkg-deb -b "$T/pkg" "$T/t.deb" >/dev/null
sed "s|@HELPER_PATH@|$T/helper|g" "$SRC/data/80agbara-snapshots.in" > "$T/apt.conf"
export AGBARA_SYSROOT="$T/sys"
ok()    { echo "ok   - $1"; }
die()   { echo "FALHOU - $1"; cat "$T/o"; exit 1; }
inst()  { apt-get -c "$T/apt.conf" install -y -qq --no-install-recommends "$T/t.deb" >"$T/o" 2>&1; }
remv()  { apt-get -c "$T/apt.conf" remove -y -qq $PKG >"$T/o" 2>&1; }
count() { ls "$T/top/@snapshots" 2>/dev/null | grep -c '^auto-' || true; }

conf true 2 0 100
inst && [ "$(count)" = 1 ] && ok "apt install cria snapshot" || die install
sleep 1; remv && [ "$(count)" = 2 ] && ok "apt remove cria snapshot" || die remove
sleep 1; inst && [ "$(count)" = 2 ] && ok "mantém só os 2 últimos" || die retencao
conf true 5 10 100
remv && [ "$(count)" = 2 ] && ok "respeita o intervalo mínimo" || die intervalo
conf false 5 0 100
inst && [ "$(count)" = 2 ] && ok "desativado não cria" || die desativado
conf true 5 0 999999
remv && [ "$(count)" = 2 ] && grep -q "Pouco espaço" "$T/o" && ok "sem espaço: avisa e o apt continua" || die espaco
conf true 5 0 100
echo "rootflags=subvol=@outro" > "$T/sys/proc/cmdline"      # simula restauração pendente
if inst; then die "devia bloquear"; fi
grep -q "Reinicie" "$T/o" && ok "restauração pendente bloqueia o apt" || die mensagem
export AGBARA_SYSROOT=/proc
inst && ok "fora do Btrfs o apt segue em silêncio" || die nao-btrfs
echo "TODOS OS TESTES DO APT PASSARAM"
