/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* helper_ops.c - criar, excluir, proteger, restaurar e medir snapshots. */
#define _GNU_SOURCE
#include "helper.h"
#include "boot.h"

#include <btrfsutil.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define FAIL(code, ...) \
    (g_set_error(error, AGBARA_ERROR, code, __VA_ARGS__), FALSE)

/* ---------- metadados ---------- */

static char *meta_path(const Ctx *c, const char *uuid)
{
    g_autofree char *file = g_strconcat(uuid, ".ini", NULL);
    return g_build_filename(c->top, SNAPDIR_NAME, META_DIR_NAME, file, NULL);
}

void meta_load(const Ctx *c, SubvolInfo *s)
{
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_autofree char *p = meta_path(c, s->uuid);
    if (*s->uuid && g_key_file_load_from_file(kf, p, G_KEY_FILE_NONE, NULL)) {
        char *origin = g_key_file_get_string(kf, "snapshot", "origin", NULL);
        if (origin && *origin) { g_free(s->origin); s->origin = origin; }
        else g_free(origin);
        s->kind = g_key_file_get_string(kf, "snapshot", "kind", NULL);
        s->tag = g_key_file_get_string(kf, "snapshot", "tag", NULL);
        s->description = g_key_file_get_string(kf, "snapshot", "description", NULL);
        s->protected_ = g_key_file_get_boolean(kf, "snapshot", "protected", NULL);
        gint64 created = g_key_file_get_int64(kf, "snapshot", "created", NULL);
        if (created > 0) s->created = created;   /* preserva a data em importados */
    }
    if (!s->origin) s->origin = g_strdup("");
    if (!s->kind) s->kind = g_strdup("");
    if (!s->tag) s->tag = g_strdup("");
    if (!s->description) s->description = g_strdup("");
}

gboolean meta_write(const Ctx *c, const SubvolInfo *s, GError **error)
{
    g_autofree char *dir = g_build_filename(c->top, SNAPDIR_NAME, META_DIR_NAME, NULL);
    if (g_mkdir_with_parents(dir, 0700) != 0)
        return FAIL(EXIT_FAILED, "Não foi possível criar %s: %s", META_DIR_NAME, g_strerror(errno));
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, "snapshot", "origin", s->origin ? s->origin : "");
    g_key_file_set_string(kf, "snapshot", "kind", s->kind ? s->kind : "");
    g_key_file_set_string(kf, "snapshot", "tag", s->tag ? s->tag : "");
    g_key_file_set_string(kf, "snapshot", "description", s->description ? s->description : "");
    g_key_file_set_boolean(kf, "snapshot", "protected", s->protected_);
    g_key_file_set_int64(kf, "snapshot", "created", s->created);
    g_autofree char *p = meta_path(c, s->uuid);
    return g_key_file_save_to_file(kf, p, error);
}

void meta_remove(const Ctx *c, const char *uuid)
{
    g_autofree char *p = meta_path(c, uuid);
    if (unlink(p) != 0 && errno != ENOENT)
        g_printerr("Aviso: metadado não removido: %s\n", g_strerror(errno));
}

gboolean ensure_snapdir(const Ctx *c, GError **error)
{
    g_autofree char *dir = abs_in_top(c, SNAPDIR_NAME);
    if (btrfs_util_is_subvolume(dir) == BTRFS_UTIL_OK) return TRUE;
    if (g_file_test(dir, G_FILE_TEST_EXISTS))
        return FAIL(EXIT_UNSUPPORTED, "%s existe mas não é um subvolume", SNAPDIR_NAME);
    const char *args[] = { "subvolume", "create", dir, NULL };
    g_autofree char *out = run_btrfs(args, error);
    if (!out) return FALSE;
    if (chmod(dir, 0700) != 0)
        return FAIL(EXIT_FAILED, "chmod: %s", g_strerror(errno));
    return TRUE;
}

/* Grava o metadado de um subvolume recém-criado em `abs`. */
static gboolean tag_new(Ctx *c, const char *rel, const char *origin, const char *kind,
                        const char *tag, const char *desc, gboolean prot, GError **error)
{
    if (!ctx_reload(c, error)) return FALSE;
    SubvolInfo *s = ctx_find(c, rel, error);
    if (!s) return FALSE;
    g_free(s->origin);      s->origin = g_strdup(origin);
    g_free(s->kind);        s->kind = g_strdup(kind);
    g_free(s->tag);         s->tag = sanitize_text(tag, 64);
    g_free(s->description); s->description = sanitize_text(desc, 500);
    s->protected_ = prot;
    return meta_write(c, s, error);
}

/* ---------- criar / excluir / proteger ---------- */

gboolean op_snapshot(Ctx *c, const char *source, const char *name, gboolean ro,
                     const char *kind, const char *tag, const char *desc, GError **error)
{
    SubvolInfo *src = ctx_find(c, source, error);
    if (!src) return FALSE;
    if (!valid_snapshot_name(name))
        return FAIL(EXIT_BAD_ARGS, "Nome inválido (use letras, números e @ . _ + -)");
    g_autofree char *origin = g_strdup(src->path);
    if (!ensure_snapdir(c, error)) return FALSE;

    g_autofree char *rel = g_build_filename(SNAPDIR_NAME, name, NULL);
    g_autofree char *from = abs_in_top(c, origin);
    g_autofree char *to = abs_in_top(c, rel);
    struct stat st;
    if (lstat(to, &st) == 0)
        return FAIL(EXIT_REFUSED, "Já existe um item chamado %s", name);

    const char *args[] = { "subvolume", "snapshot", ro ? "-r" : from,
                           ro ? from : to, ro ? to : NULL, NULL };
    g_autofree char *out = run_btrfs(args, error);
    if (!out) return FALSE;
    if (!tag_new(c, rel, origin, kind, tag, desc, FALSE, error)) return FALSE;

    const FsInfo *fs = &c->listing->fs;
    if (fs->boot_separate && !strcmp(origin, fs->root_subvol)) {
        SubvolInfo *s = ctx_find(c, rel, error);
        if (!s) return FALSE;
        if (!boot_save(c, s->uuid, error)) {
            /* Sem o kernel, o snapshot não cumpre o que promete: desfaz. */
            const char *del[] = { "subvolume", "delete", to, NULL };
            g_autofree char *ignored = run_btrfs(del, NULL);
            meta_remove(c, s->uuid);
            return FALSE;
        }
    }
    return TRUE;
}

gboolean op_create(Ctx *c, const char *source, const char *name, gboolean ro,
                   const char *tag, const char *desc, GError **error)
{
    return op_snapshot(c, source, name, ro, "manual", tag, desc, error);
}

static gboolean check_deletable(const Ctx *c, const SubvolInfo *s, GError **error)
{
    const FsInfo *fs = &c->listing->fs;
    if (s->mounted)
        return FAIL(EXIT_REFUSED, "%s está montado (em uso)", s->path);
    if (s->is_default)
        return FAIL(EXIT_REFUSED, "%s é o subvolume padrão", s->path);
    if (s->protected_)
        return FAIL(EXIT_REFUSED, "%s está protegido; remova a proteção antes", s->path);
    if (s->has_nested || !strcmp(s->path, SNAPDIR_NAME))
        return FAIL(EXIT_REFUSED, "%s contém outros subvolumes", s->path);
    if (!strcmp(s->path, fs->root_subvol) || !strcmp(s->path, fs->home_subvol))
        return FAIL(EXIT_REFUSED, "%s é usado pelo sistema", s->path);
    return TRUE;
}

gboolean op_delete(Ctx *c, char **rels, int n, GError **error)
{
    /* Valida tudo antes de apagar qualquer coisa. */
    for (int i = 0; i < n; i++) {
        SubvolInfo *s = ctx_find(c, rels[i], error);
        if (!s || !check_deletable(c, s, error)) return FALSE;
    }
    for (int i = 0; i < n; i++) {
        SubvolInfo *s = ctx_find(c, rels[i], error);
        if (!s) return FALSE;
        g_autofree char *path = abs_in_top(c, s->path);
        const char *args[] = { "subvolume", "delete", path, NULL };
        g_autofree char *out = run_btrfs(args, error);
        if (!out) return FALSE;
        meta_remove(c, s->uuid);
        boot_remove(c, s->uuid);
    }
    return TRUE;
}

gboolean op_protect(Ctx *c, const char *rel, gboolean on, GError **error)
{
    SubvolInfo *s = ctx_find(c, rel, error);
    if (!s || !ensure_snapdir(c, error)) return FALSE;
    s->protected_ = on;
    return meta_write(c, s, error);
}

/* ---------- restaurar (rollback) ---------- */

/* Abre um diretório sem seguir links simbólicos nem sair de `base`. */
static int open_beneath(int base, const char *rel)
{
    struct open_how how = {
        .flags = O_PATH | O_DIRECTORY | O_CLOEXEC,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS,
    };
    return (int)syscall(SYS_openat2, base, rel, &how, sizeof how);
}

/*
 * Snapshots não incluem subvolumes aninhados (ex.: @/var/lib/machines).
 * Movemos os do subvolume antigo para o novo, para não "sumirem" no boot.
 */
static void move_nested(const Ctx *c, const char *old_abs, const char *new_abs,
                        const char *target)
{
    g_autofree char *prefix = g_strconcat(target, "/", NULL);
    int base = open(new_abs, O_PATH | O_DIRECTORY | O_CLOEXEC);
    g_autoptr(GPtrArray) moved = g_ptr_array_new();

    for (guint i = 0; base >= 0 && i < c->listing->subvols->len; i++) {
        SubvolInfo *s = g_ptr_array_index(c->listing->subvols, i);
        if (!g_str_has_prefix(s->path, prefix)) continue;
        const char *rel = s->path + strlen(prefix);
        gboolean covered = FALSE;       /* já foi junto com o pai? */
        for (guint j = 0; j < moved->len; j++)
            if (g_str_has_prefix(rel, g_ptr_array_index(moved, j)) &&
                rel[strlen(g_ptr_array_index(moved, j))] == '/')
                covered = TRUE;
        if (covered) continue;

        g_autofree char *parent = g_path_get_dirname(rel);
        g_autofree char *leaf = g_path_get_basename(rel);
        g_autofree char *from = g_build_filename(old_abs, rel, NULL);
        int dfd = open_beneath(base, parent);
        if (dfd >= 0) {
            unlinkat(dfd, leaf, AT_REMOVEDIR);      /* diretório-vazio deixado pelo snapshot */
            if (renameat(AT_FDCWD, from, dfd, leaf) == 0)
                g_ptr_array_add(moved, (gpointer)rel);
            else
                g_printerr("Aviso: subvolume aninhado %s não foi movido: %s\n",
                           s->path, g_strerror(errno));
            close(dfd);
        } else {
            g_printerr("Aviso: subvolume aninhado %s não foi movido\n", s->path);
        }
    }
    if (base >= 0) close(base);
}

static gboolean fstab_uses_subvolid(const Ctx *c, const char *point)
{
    g_autofree char *path = sys_file(c, "etc/fstab");
    g_autofree char *data = NULL;
    if (!g_file_get_contents(path, &data, NULL, NULL)) return FALSE;
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
        g_autofree char *l = g_strdup_printf(" %s ", g_strstrip(lines[i]));
        g_strdelimit(l, "\t", ' ');
        g_autofree char *needle = g_strdup_printf(" %s ", point);
        if (l[1] != '#' && strstr(l, needle) && strstr(l, "subvolid="))
            return TRUE;
    }
    return FALSE;
}

/* O initramfs escolhe a raiz por rootflags= ou pelo subvolume padrão, não pelo fstab. */
static gboolean cmdline_mentions(const Ctx *c, const char *needle)
{
    g_autofree char *path = g_build_filename(c->sysroot, "proc/cmdline", NULL);
    g_autofree char *data = NULL;
    return g_file_get_contents(path, &data, NULL, NULL) && strstr(data, needle);
}

/*
 * Estratégia: cria uma cópia gravável do snapshot e a troca ATOMICAMENTE com o
 * subvolume em uso (renameat2 RENAME_EXCHANGE). Nunca existe um instante sem
 * "@". O antigo vira um snapshot "pre-rollback" protegido; o sistema continua
 * rodando nele até reiniciar.
 */
static gboolean do_rollback(Ctx *c, const char *snap, const char *target, GError **error)
{
    const FsInfo *fs = &c->listing->fs;
    gboolean is_root = !strcmp(target, fs->root_subvol);
    if (!*target || (!is_root && strcmp(target, fs->home_subvol)))
        return FAIL(EXIT_REFUSED, "Só é possível restaurar o subvolume de / ou de /home");
    if (fs->pending_reboot)
        return FAIL(EXIT_REFUSED, "Há uma restauração pendente: reinicie o computador antes");

    SubvolInfo *s = ctx_find(c, snap, error);
    SubvolInfo *t = s ? ctx_find(c, target, error) : NULL;
    if (!t) return FALSE;
    if (s == t || strcmp(s->origin, target))
        return FAIL(EXIT_REFUSED, "%s não é um snapshot de %s", snap, target);

    const char *point = is_root ? "/" : "/home";
    if (fstab_uses_subvolid(c, point) || (is_root && cmdline_mentions(c, "subvolid=")))
        return FAIL(EXIT_UNSUPPORTED,
                    "O boot usa subvolid= para %s; troque por subvol=%s", point, target);
    /* Para "/", root_subvol já veio do cmdline quando há rootflags=subvol=. */
    if (is_root && !t->is_default && !cmdline_mentions(c, "subvol="))
        return FAIL(EXIT_UNSUPPORTED, "Não sei como o boot escolhe o subvolume de /");

    if (!ensure_snapdir(c, error)) return FALSE;
    gboolean was_default = t->is_default;
    g_autofree char *origin = g_strdup(target);
    g_autofree char *from = abs_in_top(c, snap);
    g_autofree char *live = abs_in_top(c, target);
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autofree char *stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
    g_autofree char *flat = g_strdelimit(g_strdup(target), "/", '_');
    g_autofree char *keep_name = g_strdup_printf("pre-rollback-%s-%s", flat, stamp);
    g_autofree char *keep_rel = g_build_filename(SNAPDIR_NAME, keep_name, NULL);
    /* Duas restaurações no mesmo segundo não podem colidir. */
    for (guint n = 2; ; n++) {
        g_autofree char *probe = abs_in_top(c, keep_rel);
        struct stat st;
        if (lstat(probe, &st) != 0) break;
        g_free(keep_name);
        g_free(keep_rel);
        keep_name = g_strdup_printf("pre-rollback-%s-%s-%u", flat, stamp, n);
        keep_rel = g_build_filename(SNAPDIR_NAME, keep_name, NULL);
    }
    g_autofree char *tmp_name = g_strconcat(".new-", keep_name, NULL);
    g_autofree char *tmp = g_build_filename(c->top, SNAPDIR_NAME, tmp_name, NULL);
    g_autofree char *keep = abs_in_top(c, keep_rel);

    /* /boot separado: confere antes de mexer e guarda o estado atual. */
    gboolean sync_boot = is_root && fs->boot_separate;
    g_autofree char *snap_uuid = g_strdup(s->uuid);
    g_autofree char *old_uuid = g_strdup(t->uuid);
    if (sync_boot && (!boot_check(c, from, snap_uuid, error) ||
                      !boot_save(c, old_uuid, error)))
        return FALSE;

    const char *args[] = { "subvolume", "snapshot", from, tmp, NULL };
    g_autofree char *out = run_btrfs(args, error);
    if (!out) return FALSE;

    if (renameat2(AT_FDCWD, tmp, AT_FDCWD, live, RENAME_EXCHANGE) != 0) {
        int err = errno;
        btrfs_util_delete_subvolume(tmp, 0);
        return FAIL(EXIT_FAILED, "Falha na troca atômica: %s", g_strerror(err));
    }
    /* A partir daqui `tmp` é o subvolume ANTIGO e `live` é o restaurado. */
    if (was_default) {
        uint64_t id = 0;
        if (btrfs_util_subvolume_id(live, &id) != BTRFS_UTIL_OK ||
            btrfs_util_set_default_subvolume(c->top, id) != BTRFS_UTIL_OK) {
            renameat2(AT_FDCWD, tmp, AT_FDCWD, live, RENAME_EXCHANGE);
            btrfs_util_delete_subvolume(tmp, 0);
            return FAIL(EXIT_FAILED, "Falha ao trocar o subvolume padrão; nada foi alterado");
        }
    }
    if (sync_boot && (!boot_apply(c, live, snap_uuid, error) ||
                      !boot_update_grub(c, origin, error))) {
        /* Desfaz na ordem inversa: subvolume, kernels e menu do GRUB. */
        g_autoptr(GError) undo = NULL;
        renameat2(AT_FDCWD, tmp, AT_FDCWD, live, RENAME_EXCHANGE);
        if (was_default) {
            uint64_t id = 0;
            if (btrfs_util_subvolume_id(live, &id) == BTRFS_UTIL_OK)
                btrfs_util_set_default_subvolume(c->top, id);
        }
        btrfs_util_delete_subvolume(tmp, 0);
        if (!boot_apply(c, live, old_uuid, &undo) || !boot_update_grub(c, origin, &undo))
            g_prefix_error(error, "NÃO REINICIE antes de conferir /boot (%s). ", undo->message);
        else
            boot_remove(c, old_uuid);
        return FALSE;
    }
    const char *old_abs = tmp;
    if (rename(tmp, keep) == 0) old_abs = keep;
    else g_printerr("Aviso: o subvolume antigo ficou em %s\n", tmp_name);
    move_nested(c, old_abs, live, target);
    btrfs_util_sync(c->top);

    if (old_abs == keep) {
        g_autoptr(GError) meta_err = NULL;
        g_autofree char *desc = g_strdup_printf("Estado anterior à restauração de %s", snap);
        if (!tag_new(c, keep_rel, origin, "pre-rollback", "rollback", desc, TRUE, &meta_err))
            g_printerr("Aviso: %s\n", meta_err->message);
    }
    return TRUE;
}

gboolean op_rollback(Ctx *c, const char *snap, const char *target, GError **error)
{
    /* Na sessão de um snapshot o /boot está somente leitura. */
    gboolean remount = c->snapshot_boot && c->listing->fs.boot_separate;
    if (remount && !boot_set_writable(c, TRUE, error)) return FALSE;
    gboolean is_root = !strcmp(target, c->listing->fs.root_subvol);
    gboolean ok = do_rollback(c, snap, target, error);
    if (remount) boot_set_writable(c, FALSE, NULL);
    if (ok && c->snapshot_boot && is_root) {
        g_autofree char *flag = g_build_filename(c->sysroot, RESTORED_FLAG, NULL);
        if (!g_file_set_contents(flag, "", 0, NULL))
            g_printerr("Aviso: reinicie antes de restaurar de novo\n");
    }
    return ok;
}

/* ---------- espaço recuperável ---------- */

/* Saída: "<exclusivo>\t<total>\t<subvol>" por linha. */
gboolean op_du(Ctx *c, char **rels, int n, GError **error)
{
    for (int i = 0; i < n; i++) {
        SubvolInfo *s = ctx_find(c, rels[i], error);
        if (!s) return FALSE;
        g_autofree char *path = abs_in_top(c, s->path);
        const char *args[] = { "filesystem", "du", "-s", "--raw", path, NULL };
        g_autofree char *out = run_btrfs(args, error);
        if (!out) return FALSE;
        g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
        unsigned long long total, excl;
        if (!lines[0] || !lines[1] || sscanf(lines[1], "%llu %llu", &total, &excl) != 2)
            return FAIL(EXIT_FAILED, "Não entendi a saída de 'btrfs filesystem du'");
        g_print("%llu\t%llu\t%s\n", excl, total, s->path);
    }
    return TRUE;
}
