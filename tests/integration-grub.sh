#!/bin/sh
# Menu do GRUB, sessão de snapshot (overlay) e restauração a partir dela. Requer root.
set -eu
[ "$(id -u)" = 0 ] || { echo "Execute como root"; exit 1; }
[ "${AGBARA_NS:-}" = 1 ] || exec env AGBARA_NS=1 unshare -m --propagation private sh "$0"
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d /tmp/agbara-grub.XXXXXX)
cleanup() {
    for m in "$T/sys/boot" "$T/sys" "$T/run" "$T/sys" "$T/top"; do umount -R "$m" 2>/dev/null || true; done
    rm -rf "$T"
}
trap cleanup EXIT
ok()  { echo "ok   - $1"; }
die() { echo "FALHOU - $1"; exit 1; }
cc -std=c17 -D_DEFAULT_SOURCE -DAGBARA_TESTING -Wall -Wextra $(pkg-config --cflags glib-2.0) \
   "$SRC"/src/helper*.c "$SRC/src/boot.c" "$SRC/src/common.c" \
   -o "$T/helper" $(pkg-config --libs glib-2.0) -lbtrfsutil
cc -static "$SRC/tests/fake-update-grub.c" -o "$T/update-grub"
mkdir -p "$T/top" "$T/sys" "$T/run" "$T/ird/scripts/local-bottom"
# initrd mínimo de verdade: um com o script de snapshot, outro sem
: > "$T/ird/scripts/local-bottom/agbara-snapshot"
(cd "$T/ird" && find . | cpio -o -H newc --quiet | gzip) > "$T/initrd-novo"
rm "$T/ird/scripts/local-bottom/agbara-snapshot"
(cd "$T/ird" && find . | cpio -o -H newc --quiet | gzip) > "$T/initrd-velho"

truncate -s 600M "$T/d.img"; mkfs.btrfs -q "$T/d.img"
mount -o loop "$T/d.img" "$T/top"
btrfs -q subvolume create "$T/top/@"
DEV=$(findmnt -no SOURCE "$T/top")
mount -o subvol=@ "$DEV" "$T/sys"
for d in boot etc proc sys dev run usr/sbin var/cache; do mkdir -p "$T/sys/$d"; done
cp "$T/update-grub" "$T/sys/usr/sbin/update-grub"
echo "rootflags=subvol=@" > "$T/sys/proc/cmdline"
printf 'UUID=x / btrfs subvol=@,noatime 0 0\nUUID=y /boot btrfs noatime 0 0\n' > "$T/sys/etc/fstab"
truncate -s 200M "$T/boot.img"; mkfs.btrfs -q "$T/boot.img"
mount -o loop "$T/boot.img" "$T/sys/boot"
mkdir "$T/sys/boot/grub"
export AGBARA_SYSROOT="$T/sys" AGBARA_GRUB_MENU="$SRC/data/grub/agbara-snapshots-grub"
H="$T/helper"; CFG="$T/sys/boot/grub/agbara-snapshots.cfg"
kernel() { # versão initrd
    mkdir -p "$T/sys/usr/lib/modules/$1"; touch "$T/sys/usr/lib/modules/$1/modules.dep"
    echo "kernel $1" > "$T/sys/boot/vmlinuz-$1"; cp "$2" "$T/sys/boot/initrd.img-$1"
}

kernel 6.1 "$T/initrd-velho"
"$H" create @ sem-suporte ro "" "" || die create
grep -q "agbara-snap-" "$CFG" && die "listou initrd sem suporte"
ok "snapshot sem initramfs compatível não é listado"

cp "$T/initrd-novo" "$T/sys/boot/initrd.img-6.1"
"$H" create @ bom ro "" "" || die create
grep -q "rootflags=subvol=@snapshots/bom agbara.snapshot=1" "$CFG" || die "sem entrada: $(cat "$CFG")"
grep -q "linux /vmlinuz-6.1 " "$CFG" || die "caminho do kernel: $(cat "$CFG")"
grub-script-check "$CFG" || die "sintaxe do menu"
ok "menu atualizado ao criar, com sintaxe válida"

# kernel do snapshot removido do /boot: passa a usar a cópia guardada junto dele
rm "$T/sys/boot/vmlinuz-6.1" "$T/sys/boot/initrd.img-6.1"
kernel 6.2 "$T/initrd-novo"
rm -r "$T/sys/usr/lib/modules/6.1"
AGBARA_ROOT="$T/sys" "$AGBARA_GRUB_MENU"
grep -q "linux /@snapshots/.agbara-boot/.*/vmlinuz-6.1 " "$CFG" || die "sem a cópia: $(cat "$CFG")"
ok "usa o kernel salvo quando ele já saiu de /boot"

# sessão do snapshot: a raiz vira snapshot ro + overlay, pelo script real do initramfs
btrfs -q subvolume create "$T/top/@home"
umount "$T/sys/boot"; umount "$T/sys"
mount -o ro,subvol=@snapshots/bom "$DEV" "$T/sys"
mount -t tmpfs tmpfs "$T/run"
echo "boot=x agbara.snapshot=1" > "$T/cmdline"; : > "$T/functions"
env rootmnt="$T/sys" AGBARA_RUN="$T/run/agbara-overlay" AGBARA_CMDLINE="$T/cmdline" \
    AGBARA_FUNCTIONS="$T/functions" sh "$SRC/data/initramfs/local-bottom"
[ "$(findmnt -no FSTYPE "$T/sys")" = overlay ] || die "sem overlay"
mount --move "$T/run" "$T/sys/run"
grep -q " / " "$T/sys/etc/fstab" && die "fstab ainda monta /"
grep -q "/boot btrfs noatime,ro" "$T/sys/etc/fstab" || die "/boot devia ser ro"
touch "$T/sys/etc/temporario" || die "raiz não aceita escrita"
[ ! -e "$T/top/@snapshots/bom/etc/temporario" ] || die "o snapshot foi alterado"
ok "snapshot inicia gravável em memória, sem ser alterado"

mount -o loop "$T/boot.img" "$T/sys/boot"; mount -o remount,ro "$T/sys/boot"
echo "rootflags=subvol=@snapshots/bom agbara.snapshot=1" > "$T/sys/proc/cmdline"
L=$("$H" list) || die "helper não lista na sessão de snapshot"
echo "$L" | grep -q "snapshots/bom" || die lista
n=$(ls "$T/top/@snapshots" | wc -l)
"$H" auto && [ "$(ls "$T/top/@snapshots" | wc -l)" = "$n" ] || die "auto não devia agir"
ok "na sessão do snapshot: lista funciona e o gancho do APT não age"

"$H" rollback @snapshots/bom @ || die "rollback a partir do snapshot"
[ -f "$T/sys/boot/vmlinuz-6.1" ] && [ ! -e "$T/sys/boot/vmlinuz-6.2" ] || die "/boot não restaurado"
touch "$T/sys/boot/x" 2>/dev/null && die "/boot devia voltar a somente leitura"
[ -d "$T/top/@/usr/lib/modules/6.1" ] || die "@ não foi restaurado"
ls "$T/top/@snapshots" | grep -q pre-rollback || die "sem pre-rollback"
if "$H" rollback @snapshots/bom @ 2>/dev/null; then die "segunda restauração sem reiniciar"; fi
ok "restaura de dentro do snapshot e exige reinício"
echo "TODOS OS TESTES DO GRUB PASSARAM"
