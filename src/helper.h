/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* helper.h - contexto e operações do processo privilegiado. */
#ifndef AGBARA_HELPER_H
#define AGBARA_HELPER_H

#include "common.h"

#ifndef BTRFS_BIN
#define BTRFS_BIN "/usr/bin/btrfs"
#endif

typedef struct {
    char    *sysroot;        /* "/" em produção */
    char    *top;            /* topo (subvolid=5) montado em namespace privado */
    char    *dev_id;         /* major:minor do superbloco */
    gboolean snapshot_boot;  /* sessão iniciada de um snapshot pelo GRUB */
    Listing *listing;        /* estado atual do sistema de arquivos */
} Ctx;

/* helper.c */
char    *run_btrfs(const char *const *args, GError **error);
char    *abs_in_top(const Ctx *c, const char *rel);
gboolean ctx_reload(Ctx *c, GError **error);
SubvolInfo *ctx_find(const Ctx *c, const char *rel, GError **error);

/* Arquivo do sistema de origem: na sessão de snapshot, o do snapshot (não o da memória). */
char    *sys_file(const Ctx *c, const char *rel);

#define OVERLAY_LOWER "run/agbara-overlay/lower"
#define RESTORED_FLAG "run/agbara-overlay/restored"

/* helper_ops.c */
gboolean meta_write(const Ctx *c, const SubvolInfo *s, GError **error);
void     meta_load(const Ctx *c, SubvolInfo *s);
void     meta_remove(const Ctx *c, const char *uuid);
gboolean ensure_snapdir(const Ctx *c, GError **error);
gboolean op_create(Ctx *c, const char *source, const char *name, gboolean ro,
                   const char *tag, const char *desc, GError **error);
/* Cria o snapshot, grava os metadados e guarda /boot quando necessário. */
gboolean op_snapshot(Ctx *c, const char *source, const char *name, gboolean ro,
                     const char *kind, const char *tag, const char *desc, GError **error);
gboolean op_delete(Ctx *c, char **rels, int n, GError **error);
gboolean op_protect(Ctx *c, const char *rel, gboolean on, GError **error);
gboolean op_rollback(Ctx *c, const char *snap, const char *target, GError **error);
gboolean op_du(Ctx *c, char **rels, int n, GError **error);

/* helper_auto.c */
gboolean auto_in_chroot(void);
gboolean op_auto(Ctx *c, GError **error);

/* helper_transfer.c */
gboolean op_send(Ctx *c, const char *rel, const char *destdir, GError **error);
gboolean op_import(Ctx *c, const char *source, GError **error);

#endif
