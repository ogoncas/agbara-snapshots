#!/bin/sh
# Restauração com /boot em partição separada. Requer root.
set -eu
[ "$(id -u)" = 0 ] || { echo "Execute como root"; exit 1; }
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d /tmp/agbara-boot.XXXXXX)
cleanup() {
    for m in "$T/sys/boot" "$T/sys" "$T/top"; do umount "$m" 2>/dev/null || true; done
    rm -rf "$T"
}
trap cleanup EXIT
cc -std=c17 -D_DEFAULT_SOURCE -DAGBARA_TESTING -Wall -Wextra $(pkg-config --cflags glib-2.0) \
   "$SRC"/src/helper*.c "$SRC/src/boot.c" "$SRC/src/common.c" \
   -o "$T/helper" $(pkg-config --libs glib-2.0) -lbtrfsutil
cc -static "$SRC/tests/fake-update-grub.c" -o "$T/update-grub"
truncate -s 600M "$T/d.img"; mkfs.btrfs -q "$T/d.img"
mkdir -p "$T/top" "$T/sys"
mount -o loop "$T/d.img" "$T/top"
btrfs -q subvolume create "$T/top/@"
DEV=$(findmnt -no SOURCE "$T/top")
mount -o subvol=@ "$DEV" "$T/sys"
for d in boot etc proc sys dev run usr/sbin; do mkdir -p "$T/sys/$d"; done
cp "$T/update-grub" "$T/sys/usr/sbin/update-grub"
echo "rootflags=subvol=@" > "$T/sys/proc/cmdline"
truncate -s 64M "$T/boot.img"; mkfs.ext4 -q "$T/boot.img"
mount -o loop "$T/boot.img" "$T/sys/boot"
export AGBARA_SYSROOT="$T/sys"
H="$T/helper"; B="$T/sys/boot"
ok()  { echo "ok   - $1"; }
die() { echo "FALHOU - $1"; exit 1; }
kernel() { # instala um kernel falso: módulos na raiz, imagens em /boot
    mkdir -p "$T/sys/usr/lib/modules/$1"; touch "$T/sys/usr/lib/modules/$1/modules.dep"
    echo "kernel $1" > "$B/vmlinuz-$1"; echo "initrd $1 ${2:-}" > "$B/initrd.img-$1"
}
uuid() { btrfs subvolume show "$T/top/$1" | awk '$1=="UUID:"{print $2}'; }

kernel 6.1
"$H" create @ velho ro "" "" && ok "create com /boot separado" || die create
[ -f "$T/top/@snapshots/.agbara-boot/$(uuid @snapshots/velho)/vmlinuz-6.1" ] \
    && ok "kernel salvo junto do snapshot" || die "sem backup"
"$H" create @ velho2 ro "" ""
[ "$(stat -c %h "$T/top/@snapshots/.agbara-boot/$(uuid @snapshots/velho)/vmlinuz-6.1")" = 2 ] \
    && ok "kernels iguais não duplicam espaço" || die dedupe
"$H" list >"$T/l"; grep -q '^boot=true$' "$T/l" && ok "lista marca kernel salvo" || die lista

# atualização: kernel novo, antigo removido (como apt upgrade + autoremove)
kernel 6.2
rm -r "$B/vmlinuz-6.1" "$B/initrd.img-6.1" "$T/sys/usr/lib/modules/6.1"

# update-grub que falha precisa desfazer tudo (o snapshot restaurado é que falha)
"$H" create @ novo ro "" ""
touch "$T/sys/etc/falhar-grub"; "$H" create @ quebrado ro "" ""; rm "$T/sys/etc/falhar-grub"
"$H" rollback @snapshots/quebrado @ 2>"$T/e" && die "devia falhar" || ok "falha do grub é informada"
[ -f "$B/vmlinuz-6.2" ] && [ ! -e "$T/top/@/etc/falhar-grub" ] && ok "falha desfeita" || die "não desfez"

"$H" rollback @snapshots/velho @ && ok "rollback" || die rollback
[ -f "$B/vmlinuz-6.1" ] && [ -f "$B/initrd.img-6.1" ] && ok "kernel antigo de volta" || die "sem 6.1"
[ ! -e "$B/vmlinuz-6.2" ] && ok "kernel sem módulos saiu de /boot" || die "6.2 ficou"
grep -q '^raiz=/@$' "$B/grub.cfg" && grep -q '^vmlinuz-6.1$' "$B/grub.cfg" \
    && ok "update-grub rodou no chroot de @" || die grub

# "reinicia" e desfaz: o kernel 6.2 precisa voltar
PRE=$(basename "$(ls -d "$T/top/@snapshots"/pre-rollback-* | head -1)")
umount "$T/sys/boot"; umount "$T/sys"
mount -o subvol=@ "$DEV" "$T/sys"; mount -o loop "$T/boot.img" "$T/sys/boot"
"$H" rollback "@snapshots/$PRE" @ && [ -f "$B/vmlinuz-6.2" ] && [ ! -e "$B/vmlinuz-6.1" ] \
    && ok "desfazer traz o kernel novo de volta" || die desfazer

umount "$T/sys/boot"; umount "$T/sys"
mount -o subvol=@ "$DEV" "$T/sys"; mount -o loop "$T/boot.img" "$T/sys/boot"
# snapshot sem cópia de /boot (feito por fora) e sem kernel compatível: recusa
btrfs -q subvolume snapshot -r "$T/sys" "$T/top/@snapshots/externo"
kernel 6.3; rm -r "$T/sys/usr/lib/modules/6.2" "$B/vmlinuz-6.2" "$B/initrd.img-6.2"
"$H" rollback @snapshots/externo @ 2>"$T/e" && die "devia recusar" || ok "recusa sem kernel compatível"
[ -f "$B/vmlinuz-6.3" ] && ok "/boot intacto" || die "boot alterado"

U=$(uuid @snapshots/velho2)
"$H" delete @snapshots/velho2 && [ ! -e "$T/top/@snapshots/.agbara-boot/$U" ] \
    && ok "excluir remove a cópia de /boot" || die "cópia sobrou"
echo "TODOS OS TESTES DE /boot PASSARAM"
