/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/*
 * boot.h - /boot em partição separada não entra no snapshot do Btrfs.
 * Guardamos kernel e initrd ao lado dos snapshots, em
 * @snapshots/.agbara-boot/<uuid>/, e os devolvemos na restauração.
 */
#ifndef AGBARA_BOOT_H
#define AGBARA_BOOT_H

#include "helper.h"

/* Copia os kernels de /boot para o backup do subvolume `uuid`. */
gboolean boot_save(const Ctx *c, const char *uuid, GError **error);
gboolean boot_has_backup(const Ctx *c, const char *uuid);
void     boot_remove(const Ctx *c, const char *uuid);

/* Verifica, sem alterar nada, se dá para restaurar /boot para a raiz `root`. */
gboolean boot_check(const Ctx *c, const char *root, const char *uuid, GError **error);

/* Deixa em /boot só kernels que têm módulos em `root`, repondo os salvos. */
gboolean boot_apply(const Ctx *c, const char *root, const char *uuid, GError **error);

/* Executa update-grub em chroot no subvolume `subvol`, já restaurado. */
gboolean boot_update_grub(const Ctx *c, const char *subvol, GError **error);

/* Monta o /boot real como leitura e escrita (ou volta a somente leitura). */
gboolean boot_set_writable(const Ctx *c, gboolean on, GError **error);
/* Regenera o submenu de snapshots do GRUB; falhas só geram aviso. */
void     boot_refresh_menu(const Ctx *c);

#endif
