/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* helper_auto.c - snapshot automático chamado pelo gancho do APT. */
#include "helper.h"

#include <sys/stat.h>

typedef struct { gboolean enabled; guint keep, min_interval; guint64 min_free; } AutoConf;

static guint64 conf_uint(GKeyFile *kf, const char *key, guint64 fallback)
{
    g_autoptr(GError) e = NULL;
    guint64 v = g_key_file_get_uint64(kf, "auto", key, &e);
    return e ? fallback : v;
}

static AutoConf load_conf(const Ctx *c)
{
    AutoConf a = { TRUE, 5, 5, 1024 };
    g_autofree char *path = g_build_filename(c->sysroot, "etc/agbara-snapshots.conf", NULL);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) return a;
    g_autoptr(GError) e = NULL;
    gboolean on = g_key_file_get_boolean(kf, "auto", "enabled", &e);
    if (!e) a.enabled = on;
    a.keep = (guint)CLAMP(conf_uint(kf, "keep", a.keep), 1, 500);
    a.min_interval = (guint)MIN(conf_uint(kf, "min_interval", a.min_interval), 1440);
    a.min_free = conf_uint(kf, "min_free", a.min_free);
    return a;
}

/* Em chroot (instalador, live-build) não há o que fotografar. */
gboolean auto_in_chroot(void)
{
    struct stat a, b;
    return stat("/", &a) == 0 && stat("/proc/1/root/", &b) == 0 &&
           (a.st_dev != b.st_dev || a.st_ino != b.st_ino);
}

gboolean op_auto(Ctx *c, GError **error)
{
    AutoConf conf = load_conf(c);
    /* Na sessão de um snapshot nada persiste: não há o que fotografar. */
    if (!conf.enabled || c->snapshot_boot) return TRUE;

    const FsInfo *fs = &c->listing->fs;
    if (fs->pending_reboot) {
        g_set_error_literal(error, AGBARA_ERROR, EXIT_BLOCK_APT,
            "Há uma restauração pendente. Reinicie o computador antes de instalar, "
            "remover ou atualizar programas.");
        return FALSE;
    }
    if (!*fs->root_subvol) return TRUE;           /* layout sem "@": nada a fazer */

    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    for (guint i = 0; i < c->listing->subvols->len; i++) {
        const SubvolInfo *s = g_ptr_array_index(c->listing->subvols, i);
        if (!g_strcmp0(s->kind, "auto") && now - s->created >= 0 &&
            now - s->created < (gint64)conf.min_interval * 60)
            return TRUE;                          /* já há um recente */
    }
    if (fs->free_est < conf.min_free * 1024 * 1024) {
        g_set_error_literal(error, AGBARA_ERROR, EXIT_REFUSED,
                            "Pouco espaço livre: snapshot automático não criado");
        return FALSE;
    }

    g_autoptr(GDateTime) dt = g_date_time_new_now_local();
    g_autofree char *name = g_date_time_format(dt, "auto-%Y%m%d-%H%M%S");
    g_autofree char *source = g_strdup(fs->root_subvol);
    if (!op_snapshot(c, source, name, TRUE, "auto", "apt",
                     "Antes de instalar, remover ou atualizar", error))
        return FALSE;
    g_print("Agbara Snapshots: snapshot %s criado.\n", name);

    /* Retenção: apaga os automáticos mais antigos (nunca os protegidos). */
    if (!ctx_reload(c, error)) return FALSE;
    g_autoptr(GPtrArray) old = retention_candidates(c->listing->subvols, "auto", conf.keep);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < old->len; i++)
        g_ptr_array_add(paths, g_strdup(((SubvolInfo *)g_ptr_array_index(old, i))->path));
    return paths->len ? op_delete(c, (char **)paths->pdata, (int)paths->len, error) : TRUE;
}
