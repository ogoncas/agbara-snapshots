#!/bin/sh
# Teste de integração do helper em Btrfs real (imagens em loop). Requer root.
set -eu
[ "$(id -u)" = 0 ] || { echo "Execute como root (make integration)"; exit 1; }
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d /tmp/agbara-it.XXXXXX)
cleanup() {
    for m in "$T/sys/home" "$T/sys" "$T/top" "$T/ext"; do umount "$m" 2>/dev/null || true; done
    rm -rf "$T"
}
trap cleanup EXIT

cc -std=c17 -D_DEFAULT_SOURCE -DAGBARA_TESTING -Wall -Wextra $(pkg-config --cflags glib-2.0) \
   "$SRC/src/helper.c" "$SRC/src/helper_ops.c" "$SRC/src/helper_transfer.c" "$SRC/src/helper_auto.c" "$SRC/src/boot.c" "$SRC/src/common.c" \
   -o "$T/helper" $(pkg-config --libs glib-2.0) -lbtrfsutil

for i in disk ext; do truncate -s 600M "$T/$i.img"; mkfs.btrfs -q "$T/$i.img"; done
mkdir -p "$T/top" "$T/sys" "$T/ext"
mount -o loop "$T/disk.img" "$T/top"
mount -o loop "$T/ext.img" "$T/ext"
btrfs -q subvolume create "$T/top/@"
btrfs -q subvolume create "$T/top/@home"
DEV=$(findmnt -no SOURCE "$T/top")
mount -o subvol=@ "$DEV" "$T/sys"
mkdir -p "$T/sys/home" "$T/sys/etc" "$T/sys/proc" "$T/sys/var/lib"
mount -o subvol=@home "$DEV" "$T/sys/home"
btrfs -q subvolume create "$T/sys/var/lib/machines"
echo dentro > "$T/sys/var/lib/machines/f"
echo "root=/dev/x rootflags=subvol=@ quiet" > "$T/sys/proc/cmdline"
printf 'X / btrfs subvol=@ 0 0\nX /home btrfs subvol=@home 0 0\n' > "$T/sys/etc/fstab"
echo versao1 > "$T/sys/etc/versao"

export AGBARA_SYSROOT="$T/sys"
H="$T/helper"
ok()   { echo "ok   - $1"; }
die()  { echo "FALHOU - $1"; exit 1; }
deny() { d=$1; shift; if "$H" "$@" >"$T/o" 2>"$T/e"; then die "$d"; else ok "$d ($(tail -1 "$T/e"))"; fi; }

"$H" list >"$T/l" && grep -q '^root=@$' "$T/l" && ok "list" || die "list"
"$H" create @ s1 ro etiqueta "antes da mudanca" && ok "create ro" || die "create"
"$H" create @ s2 rw "" "" && ok "create rw" || die "create rw"
"$H" create @home h1 ro "" "" && ok "create home" || die "create home"
deny "nome repetido" create @ s1 ro "" ""
deny "nome com barra" create @ ../x ro "" ""
deny "origem com .." create @/../@home z ro "" ""
deny "excluir @ montado" delete @
deny "excluir @snapshots" delete @snapshots
"$H" protect @snapshots/s2 on && ok "proteger" || die "proteger"
deny "excluir protegido" delete @snapshots/s2
deny "lote com protegido não apaga nada" delete @snapshots/s1 @snapshots/s2
[ -d "$T/top/@snapshots/s1" ] || die "s1 sumiu"
"$H" protect @snapshots/s2 off
"$H" delete @snapshots/s2 && [ ! -e "$T/top/@snapshots/s2" ] && ok "excluir" || die "excluir"
"$H" du @snapshots/s1 >"$T/o" && grep -q '@snapshots/s1' "$T/o" && ok "du" || die "du"

# send completo, incremental, import
dd if=/dev/urandom of="$T/sys/etc/blob" bs=1M count=20 status=none
"$H" create @ s3 ro t3 ""
echo cancel >"$T/c"
deny "send cancelado" send @snapshots/s3 "$T/ext" <"$T/c"
[ ! -e "$T/ext/s3" ] && ok "cancelamento não deixa resto" || die "resto parcial"
"$H" send @snapshots/s1 "$T/ext" >"$T/o" </dev/null && grep -q 'MODE completo' "$T/o" && ok "send completo" || die "send"
"$H" send @snapshots/s3 "$T/ext" >"$T/o" </dev/null && grep -q 'MODE incremental' "$T/o" && ok "send incremental" || die "send -p"
cmp "$T/sys/etc/blob" "$T/ext/s3/etc/blob" && ok "conteúdo íntegro" || die "conteúdo"
deny "send repetido" send @snapshots/s1 "$T/ext"
deny "send para o mesmo disco" send @snapshots/s1 "$T/sys/etc"
deny "send para não-btrfs" send @snapshots/s1 /dev
"$H" delete @snapshots/s1
"$H" import "$T/ext/s1" >/dev/null </dev/null && ok "import" || die "import"
"$H" list >"$T/l"; grep -q '^kind=imported$' "$T/l" && ok "import com metadados" || die "meta import"

# rollback
echo versao2 > "$T/sys/etc/versao"
deny "rollback em destino errado" rollback @snapshots/s1 @home
"$H" rollback @snapshots/s1 @ && ok "rollback" || die "rollback"
[ "$(cat "$T/top/@/etc/versao")" = versao1 ] && ok "@ restaurado" || die "@ errado"
[ "$(cat "$T/top/@/var/lib/machines/f")" = dentro ] && ok "subvolume aninhado preservado" || die "aninhado"
PRE=$(ls -d "$T/top/@snapshots"/pre-rollback-* | head -1)
[ "$(cat "$PRE/etc/versao")" = versao2 ] && ok "estado anterior guardado" || die "pre"
"$H" list >"$T/l"; grep -q '^pending_reboot=true$' "$T/l" && ok "reboot pendente detectado" || die "pendente"
deny "segundo rollback antes do reboot" rollback @snapshots/s3 @
deny "excluir o subvolume ainda em uso" delete "@snapshots/$(basename "$PRE")"
# "reinicia"
umount "$T/sys/home"; umount "$T/sys"
mount -o subvol=@ "$DEV" "$T/sys"; mount -o subvol=@home "$DEV" "$T/sys/home"
"$H" list >"$T/l"; grep -q '^pending_reboot=false$' "$T/l" && ok "após reboot" || die "reboot"
"$H" rollback "@snapshots/$(basename "$PRE")" @ && [ "$(cat "$T/top/@/etc/versao")" = versao2 ] \
    && ok "desfazer a restauração" || die "desfazer"
[ -z "$(ls -A "$T/top/@snapshots" | grep '^\.new-' || true)" ] && ok "sem temporários" || die "temporário sobrando"
echo "TODOS OS TESTES PASSARAM"
