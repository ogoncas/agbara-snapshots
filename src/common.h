/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* common.h - definições compartilhadas entre a GUI (sem privilégios) e o helper (root). */
#ifndef AGBARA_COMMON_H
#define AGBARA_COMMON_H

#include <glib.h>

#ifndef HELPER_PATH
#define HELPER_PATH "/usr/libexec/agbara-snapshots-helper"
#endif

#define AGBARA_VERSION "1.1.0"

#define SNAPDIR_NAME  "@snapshots"      /* subvolume no topo (subvolid=5) */
#define META_DIR_NAME ".agbara-meta"    /* metadados, um .ini por UUID */

/* Códigos de saída do helper (126/127 são reservados pelo pkexec). */
typedef enum {
    EXIT_OK = 0,
    EXIT_FAILED = 1,        /* a operação Btrfs falhou */
    EXIT_BAD_ARGS = 2,      /* argumento inválido */
    EXIT_UNSUPPORTED = 3,   /* não é Btrfs / layout não suportado */
    EXIT_REFUSED = 4,       /* recusada por uma regra de segurança */
    EXIT_BLOCK_APT = 10     /* "auto": o APT não deve prosseguir */
} HelperExit;

#define AGBARA_ERROR (agbara_error_quark())
GQuark agbara_error_quark(void);     /* o código do GError é um HelperExit */

/* Um subvolume, como o helper o descreve. Strings nunca são NULL após o parse. */
typedef struct {
    guint64  id;
    char    *path;          /* relativo ao topo do sistema de arquivos */
    char    *uuid, *parent_uuid, *received_uuid;
    char    *origin;        /* subvolume de origem, ex.: "@" */
    char    *kind;          /* manual | auto | pre-rollback | imported | "" (externo) */
    char    *tag, *description;
    gint64   created;       /* epoch */
    gboolean readonly, mounted, is_default, protected_, snapshot, has_nested, has_boot;
} SubvolInfo;

typedef struct {
    char    *device;
    guint64  size, used, free_est;
    char    *root_subvol, *home_subvol;   /* "" quando não há */
    gboolean pending_reboot, boot_separate;
} FsInfo;

typedef struct {
    FsInfo     fs;
    GPtrArray *subvols;     /* SubvolInfo* */
} Listing;

void     subvol_info_free(SubvolInfo *s);
void     listing_free(Listing *l);
char    *listing_serialize(const Listing *l);
Listing *listing_parse(const char *data, GError **error);

/* Validação de entradas: usada nos DOIS lados (o helper nunca confia na GUI). */
gboolean valid_snapshot_name(const char *name);
gboolean valid_rel_path(const char *path);
char    *sanitize_text(const char *text, gsize max_bytes);

/* Retenção: devolve (sem posse) os snapshots do tipo `kind` que excedem os `keep`
 * mais recentes de cada origem. Protegidos e montados nunca entram. */
GPtrArray *retention_candidates(const GPtrArray *subvols, const char *kind, guint keep);

/* Parsing da saída do btrfs-progs. */
gboolean parse_fs_usage(const char *out, guint64 *size, guint64 *used, guint64 *free_est);

#endif
