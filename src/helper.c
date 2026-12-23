/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/*
 * agbara-snapshots-helper - única parte que roda como root (via pkexec).
 * Aceita um conjunto fechado de subcomandos, nunca usa shell e só opera em
 * subvolumes que ele mesmo encontrou no sistema de arquivos da raiz.
 */
#define _GNU_SOURCE
#include "helper.h"
#include "boot.h"

#include <btrfsutil.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define RUN_DIR "/run/agbara-snapshots"

typedef struct { char *root, *point, *fstype, *source, *dev; } Mnt;

static void mnt_free(Mnt *m)
{
    g_free(m->root); g_free(m->point); g_free(m->fstype);
    g_free(m->source); g_free(m->dev); g_free(m);
}

/* Lê /proc/self/mountinfo; campos com espaço vêm como \040. */
static GPtrArray *read_mounts(GError **error)
{
    g_autofree char *data = NULL;
    if (!g_file_get_contents("/proc/self/mountinfo", &data, NULL, error))
        return NULL;
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)mnt_free);
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
        char *sep = strstr(lines[i], " - ");
        if (!sep) continue;
        *sep = '\0';
        g_auto(GStrv) a = g_strsplit(lines[i], " ", -1);
        g_auto(GStrv) b = g_strsplit(sep + 3, " ", -1);
        if (g_strv_length(a) < 5 || g_strv_length(b) < 2) continue;
        Mnt *m = g_new0(Mnt, 1);
        m->dev    = g_strdup(a[2]);
        m->root   = g_strcompress(a[3]);
        m->point  = g_strcompress(a[4]);
        m->fstype = g_strdup(b[0]);
        m->source = g_strcompress(b[1]);
        g_ptr_array_add(out, m);
    }
    return out;
}

/* A última entrada vence (montagens sobrepostas). */
static Mnt *mnt_at(GPtrArray *mounts, const char *point)
{
    for (guint i = mounts->len; i > 0; i--) {
        Mnt *m = g_ptr_array_index(mounts, i - 1);
        if (!strcmp(m->point, point)) return m;
    }
    return NULL;
}

static gboolean booted_from_snapshot(const Ctx *c)
{
    g_autofree char *path = g_build_filename(c->sysroot, "proc/cmdline", NULL);
    g_autofree char *data = NULL;
    if (!g_file_get_contents(path, &data, NULL, NULL)) return FALSE;
    g_auto(GStrv) w = g_strsplit_set(data, " \n", -1);
    return g_strv_contains((const char *const *)w, "agbara.snapshot=1");
}

/* A montagem Btrfs da raiz. Num boot de snapshot "/" é um overlay sobre ela. */
static Mnt *root_mount(Ctx *c, GPtrArray *mounts)
{
    Mnt *root = mnt_at(mounts, c->sysroot);
    if (root && !strcmp(root->fstype, "overlay") && booted_from_snapshot(c)) {
        g_autofree char *point = g_build_filename(c->sysroot, OVERLAY_LOWER, NULL);
        Mnt *lower = mnt_at(mounts, point);
        if (lower) {
            c->snapshot_boot = TRUE;
            return lower;
        }
    }
    return root;
}

char *sys_file(const Ctx *c, const char *rel)
{
    return g_build_filename(c->sysroot, c->snapshot_boot ? OVERLAY_LOWER : "", rel, NULL);
}

char *run_btrfs(const char *const *args, GError **error)
{
    g_autoptr(GPtrArray) argv = g_ptr_array_new();
    g_ptr_array_add(argv, (gpointer)BTRFS_BIN);
    for (; *args; args++) g_ptr_array_add(argv, (gpointer)*args);
    g_ptr_array_add(argv, NULL);

    char *env[] = { "LC_ALL=C.UTF-8", "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };
    g_autofree char *out = NULL, *err = NULL;
    int status = 0;
    if (!g_spawn_sync("/", (char **)argv->pdata, env, G_SPAWN_DEFAULT,
                      NULL, NULL, &out, &err, &status, error))
        return NULL;
    if (!g_spawn_check_wait_status(status, NULL)) {
        g_set_error(error, AGBARA_ERROR, EXIT_FAILED, "btrfs falhou: %s",
                    err && *g_strstrip(err) ? err : "erro desconhecido");
        return NULL;
    }
    return g_steal_pointer(&out);
}

char *abs_in_top(const Ctx *c, const char *rel)
{
    return g_build_filename(c->top, rel, NULL);
}

SubvolInfo *ctx_find(const Ctx *c, const char *rel, GError **error)
{
    if (valid_rel_path(rel)) {
        for (guint i = 0; i < c->listing->subvols->len; i++) {
            SubvolInfo *s = g_ptr_array_index(c->listing->subvols, i);
            if (!strcmp(s->path, rel)) return s;
        }
    }
    g_set_error(error, AGBARA_ERROR, EXIT_BAD_ARGS, "Subvolume inexistente: %s", rel);
    return NULL;
}

/* Valor de "subvol=" numa lista de opções de montagem, sem a barra inicial. */
static char *subvol_option(const char *opts)
{
    if (!opts) return NULL;
    g_auto(GStrv) v = g_strsplit(opts, ",", -1);
    for (guint i = 0; v[i]; i++)
        if (g_str_has_prefix(v[i], "subvol=")) {
            const char *p = v[i] + 7;
            while (*p == '/') p++;
            return g_strdup(p);
        }
    return NULL;
}

/* Subvolume que o PRÓXIMO boot montará em `point` (cmdline, depois fstab). */
static char *configured_subvol(const Ctx *c, const char *point)
{
    char *found = NULL;
    /* Num boot de snapshot o cmdline aponta para o snapshot: vale só o fstab. */
    if (!strcmp(point, "/") && !c->snapshot_boot) {
        g_autofree char *path = g_build_filename(c->sysroot, "proc/cmdline", NULL);
        g_autofree char *data = NULL;
        if (g_file_get_contents(path, &data, NULL, NULL)) {
            g_auto(GStrv) w = g_strsplit_set(data, " \n", -1);
            for (guint i = 0; w[i]; i++)
                if (g_str_has_prefix(w[i], "rootflags=")) {
                    g_free(found);
                    found = subvol_option(w[i] + 10);
                }
        }
        if (found) return found;
    }
    g_autofree char *path = sys_file(c, "etc/fstab");
    g_autofree char *data = NULL;
    if (!g_file_get_contents(path, &data, NULL, NULL)) return NULL;
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
        g_auto(GStrv) f = g_strsplit_set(g_strstrip(lines[i]), " \t", -1);
        const char *field[4] = { 0 };
        guint n = 0;
        for (guint j = 0; f[j] && n < 4; j++)
            if (*f[j]) field[n++] = f[j];
        if (n == 4 && *field[0] != '#' && !strcmp(field[1], point))
            return subvol_option(field[3]);
    }
    return NULL;
}

static char *uuid_str(const uint8_t u[16])
{
    static const uint8_t zero[16];
    if (!memcmp(u, zero, 16)) return g_strdup("");
    return g_strdup_printf("%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
        u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

/* Relê subvolumes, montagens e uso de espaço. */
gboolean ctx_reload(Ctx *c, GError **error)
{
    g_autoptr(GPtrArray) mounts = read_mounts(error);
    if (!mounts) return FALSE;
    Mnt *root = root_mount(c, mounts);
    if (!root) {
        g_set_error_literal(error, AGBARA_ERROR, EXIT_UNSUPPORTED, "Raiz não encontrada");
        return FALSE;
    }

    listing_free(c->listing);
    Listing *l = c->listing = g_new0(Listing, 1);
    l->subvols = g_ptr_array_new_with_free_func((GDestroyNotify)subvol_info_free);
    l->fs.device = g_strdup(root->source);

    g_autofree char *home_point = g_build_filename(c->sysroot, "home", NULL);
    g_autofree char *boot_point = g_build_filename(c->sysroot, "boot", NULL);
    Mnt *home = mnt_at(mounts, home_point);
    if (home && strcmp(home->dev, c->dev_id)) home = NULL;
    l->fs.boot_separate = mnt_at(mounts, boot_point) != NULL;

    char *conf_root = configured_subvol(c, "/");
    l->fs.root_subvol = conf_root ? conf_root : g_strdup(c->snapshot_boot ? "" : root->root + 1);
    char *conf_home = home ? configured_subvol(c, "/home") : NULL;
    l->fs.home_subvol = conf_home ? conf_home : g_strdup(home ? home->root + 1 : "");
    /* Se o que está montado difere do configurado, há um rollback esperando reboot. */
    g_autofree char *restored = g_build_filename(c->sysroot, RESTORED_FLAG, NULL);
    gboolean root_pending = c->snapshot_boot ? g_file_test(restored, G_FILE_TEST_EXISTS)
                                             : strcmp(root->root + 1, l->fs.root_subvol) != 0;
    l->fs.pending_reboot = root_pending || (home && strcmp(home->root + 1, l->fs.home_subvol));

    uint64_t default_id = 0;
    btrfs_util_get_default_subvolume(c->top, &default_id);

    struct btrfs_util_subvolume_iterator *it = NULL;
    enum btrfs_util_error e = btrfs_util_create_subvolume_iterator(c->top, 5, 0, &it);
    if (e != BTRFS_UTIL_OK) {
        g_set_error(error, AGBARA_ERROR, EXIT_FAILED, "Falha ao listar: %s", btrfs_util_strerror(e));
        return FALSE;
    }
    char *path = NULL;
    struct btrfs_util_subvolume_info info;
    while ((e = btrfs_util_subvolume_iterator_next_info(it, &path, &info)) == BTRFS_UTIL_OK) {
        SubvolInfo *s = g_new0(SubvolInfo, 1);
        s->id = info.id;
        s->path = g_strdup(path);
        free(path);
        s->uuid = uuid_str(info.uuid);
        s->parent_uuid = uuid_str(info.parent_uuid);
        s->received_uuid = uuid_str(info.received_uuid);
        s->created = info.otime.tv_sec;
        s->readonly = (info.flags & 1) != 0;       /* BTRFS_ROOT_SUBVOL_RDONLY */
        s->is_default = info.id == default_id;
        /* "@" restaurado tem UUID pai, mas continua sendo um subvolume do sistema. */
        s->snapshot = (*s->parent_uuid || *s->received_uuid ||
                       g_str_has_prefix(s->path, SNAPDIR_NAME "/")) &&
                      strcmp(s->path, l->fs.root_subvol) && strcmp(s->path, l->fs.home_subvol);

        g_autofree char *as_root = g_strconcat("/", s->path, NULL);
        g_autofree char *inside = g_strconcat(as_root, "/", NULL);
        for (guint i = 0; i < mounts->len; i++) {
            Mnt *m = g_ptr_array_index(mounts, i);
            if (!strcmp(m->dev, c->dev_id) &&
                (!strcmp(m->root, as_root) || g_str_has_prefix(m->root, inside)))
                s->mounted = TRUE;
        }
        g_ptr_array_add(l->subvols, s);
    }
    btrfs_util_destroy_subvolume_iterator(it);
    if (e != BTRFS_UTIL_ERROR_STOP_ITERATION) {
        g_set_error(error, AGBARA_ERROR, EXIT_FAILED, "Falha ao listar: %s", btrfs_util_strerror(e));
        return FALSE;
    }

    /* Origem (pelo parent UUID), aninhamento e metadados. */
    for (guint i = 0; i < l->subvols->len; i++) {
        SubvolInfo *s = g_ptr_array_index(l->subvols, i);
        g_autofree char *prefix = g_strconcat(s->path, "/", NULL);
        for (guint j = 0; j < l->subvols->len; j++) {
            SubvolInfo *o = g_ptr_array_index(l->subvols, j);
            if (g_str_has_prefix(o->path, prefix)) s->has_nested = TRUE;
            if (!s->origin && *s->parent_uuid && !strcmp(o->uuid, s->parent_uuid))
                s->origin = g_strdup(o->path);
        }
        meta_load(c, s);
        s->has_boot = boot_has_backup(c, s->uuid);
    }

    const char *usage_args[] = { "filesystem", "usage", "-b", c->top, NULL };
    g_autofree char *out = run_btrfs(usage_args, error);
    if (!out) return FALSE;
    if (!parse_fs_usage(out, &l->fs.size, &l->fs.used, &l->fs.free_est)) {
        g_set_error_literal(error, AGBARA_ERROR, EXIT_FAILED,
                            "Não entendi a saída de 'btrfs filesystem usage'");
        return FALSE;
    }
    return TRUE;
}

/* Monta o topo do Btrfs num mount namespace privado: some junto com o processo. */
static gboolean ctx_init(Ctx *c, gboolean exclusive, int wait_seconds, GError **error)
{
    c->sysroot = g_strdup("/");
#ifdef AGBARA_TESTING
    if (g_getenv("AGBARA_SYSROOT")) {
        g_free(c->sysroot);
        c->sysroot = g_strdup(g_getenv("AGBARA_SYSROOT"));
    }
#endif
    g_autoptr(GPtrArray) mounts = read_mounts(error);
    if (!mounts) return FALSE;
    Mnt *root = root_mount(c, mounts);
    if (!root || strcmp(root->fstype, "btrfs")) {
        g_set_error_literal(error, AGBARA_ERROR, EXIT_UNSUPPORTED,
                            "O sistema de arquivos raiz não é Btrfs");
        return FALSE;
    }
    c->dev_id = g_strdup(root->dev);

    if (g_mkdir_with_parents(RUN_DIR "/top", 0700) != 0 ||
        unshare(CLONE_NEWNS) != 0 ||
        mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0 ||
        mount(root->source, RUN_DIR "/top", "btrfs", MS_NOSUID | MS_NODEV, "subvolid=5") != 0) {
        g_set_error(error, AGBARA_ERROR, EXIT_FAILED,
                    "Não foi possível montar o topo do Btrfs: %s", g_strerror(errno));
        return FALSE;
    }
    c->top = g_strdup(RUN_DIR "/top");

    /* Uma alteração de cada vez. Listar, medir e enviar apenas leem: um backup
     * demorado não pode impedir o snapshot automático do APT. */
    if (exclusive) {
        int fd = open(RUN_DIR "/lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        int locked = -1;
        for (int i = 0; fd >= 0; i++) {
            locked = flock(fd, LOCK_EX | LOCK_NB);
            if (locked == 0 || i >= wait_seconds) break;
            sleep(1);
        }
        if (locked != 0) {
            g_set_error_literal(error, AGBARA_ERROR, EXIT_REFUSED,
                                "Outra operação de snapshot está em andamento");
            return FALSE;
        }
    }
    return ctx_reload(c, error);
}

static int usage(void)
{
    fprintf(stderr, "uso: agbara-snapshots-helper list\n"
                    "       create ORIGEM NOME ro|rw TAG DESCRIÇÃO\n"
                    "       delete SUBVOL...\n"
                    "       protect SUBVOL on|off\n"
                    "       rollback SNAPSHOT DESTINO\n"
                    "       du SUBVOL...\n"
                    "       send SNAPSHOT DIRETÓRIO\n"
                    "       import CAMINHO\n"
                    "       auto\n");
    return EXIT_BAD_ARGS;
}

int main(int argc, char **argv)
{
    umask(022);
    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) return usage();
    if (geteuid() != 0) {
        fprintf(stderr, "ERRO: o helper precisa ser executado via pkexec\n");
        return EXIT_REFUSED;
    }

    const char *cmd = argv[1];
    int n = argc - 2;
    char **a = argv + 2;
    gboolean known =
        (!strcmp(cmd, "list") && n == 0) || (!strcmp(cmd, "create") && n == 5) ||
        (!strcmp(cmd, "delete") && n >= 1) || (!strcmp(cmd, "protect") && n == 2) ||
        (!strcmp(cmd, "rollback") && n == 2) || (!strcmp(cmd, "du") && n >= 1) ||
        (!strcmp(cmd, "send") && n == 2) || (!strcmp(cmd, "import") && n == 1) ||
        (!strcmp(cmd, "auto") && n == 0);
    if (!known) return usage();

    Ctx ctx = { 0 };
    g_autoptr(GError) error = NULL;
    gboolean automatic = !strcmp(cmd, "auto");
    gboolean readonly = !strcmp(cmd, "list") || !strcmp(cmd, "du") || !strcmp(cmd, "send");
#ifndef AGBARA_TESTING
    if (automatic && auto_in_chroot()) return EXIT_OK;
#endif
    gboolean ok = ctx_init(&ctx, !readonly, automatic ? 15 : 0, &error);
    /* Sem Btrfs (ex.: live USB), o gancho do APT fica em silêncio. */
    if (!ok && automatic && g_error_matches(error, AGBARA_ERROR, EXIT_UNSUPPORTED))
        return EXIT_OK;
    if (ok) {
        if (!strcmp(cmd, "list")) {
            g_autofree char *out = listing_serialize(ctx.listing);
            fputs(out, stdout);
        } else if (automatic) {
            ok = op_auto(&ctx, &error);
        } else if (!strcmp(cmd, "create")) {
            ok = op_create(&ctx, a[0], a[1], strcmp(a[2], "rw") != 0, a[3], a[4], &error);
        } else if (!strcmp(cmd, "delete")) {
            ok = op_delete(&ctx, a, n, &error);
        } else if (!strcmp(cmd, "protect")) {
            ok = op_protect(&ctx, a[0], !strcmp(a[1], "on"), &error);
        } else if (!strcmp(cmd, "rollback")) {
            ok = op_rollback(&ctx, a[0], a[1], &error);
        } else if (!strcmp(cmd, "du")) {
            ok = op_du(&ctx, a, n, &error);
        } else if (!strcmp(cmd, "send")) {
            ok = op_send(&ctx, a[0], a[1], &error);
        } else {
            ok = op_import(&ctx, a[0], &error);
        }
    }

    if (ok && (automatic || !strcmp(cmd, "create") || !strcmp(cmd, "delete") ||
               !strcmp(cmd, "rollback") || !strcmp(cmd, "import")))
        boot_refresh_menu(&ctx);

    if (ctx.top) umount2(ctx.top, MNT_DETACH);
    if (!ok) {
        fprintf(stderr, automatic ? "Agbara Snapshots: %s\n" : "ERRO: %s\n", error ? error->message : "falha desconhecida");
        return error && error->domain == AGBARA_ERROR ? error->code : EXIT_FAILED;
    }
    return EXIT_OK;
}
