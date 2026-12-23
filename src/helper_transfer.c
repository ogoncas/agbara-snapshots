/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/*
 * helper_transfer.c - btrfs send | btrfs receive, com progresso e cancelamento.
 * Protocolo: imprime "PROGRESS <bytes>" no stdout; lê "cancel" do stdin.
 */
#define _GNU_SOURCE
#include "helper.h"

#include <btrfsutil.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define FAIL(code, ...) \
    (g_set_error(error, AGBARA_ERROR, code, __VA_ARGS__), FALSE)

/* Copia a saída do send para o receive, contando bytes. */
static gboolean relay(int in, int out, GError **error)
{
    static char buf[1 << 17];
    guint64 total = 0;
    gint64 last = 0;
    struct pollfd p[2] = { { in, POLLIN, 0 }, { STDIN_FILENO, POLLIN, 0 } };

    for (;;) {
        if (poll(p, 2, 200) < 0 && errno != EINTR)
            return FAIL(EXIT_FAILED, "poll: %s", g_strerror(errno));
        if (p[1].revents) {
            char cmd[16] = { 0 };
            ssize_t n = read(STDIN_FILENO, cmd, sizeof cmd - 1);
            if (n > 0 && g_str_has_prefix(cmd, "cancel"))
                return FAIL(EXIT_FAILED, "Operação cancelada");
            if (n <= 0) p[1].fd = -1;           /* EOF: para de observar */
        }
        if (p[0].revents) {
            ssize_t n = read(in, buf, sizeof buf);
            if (n == 0) return TRUE;
            if (n < 0) {
                if (errno == EINTR) continue;
                return FAIL(EXIT_FAILED, "Leitura do send: %s", g_strerror(errno));
            }
            for (ssize_t off = 0; off < n;) {
                ssize_t w = write(out, buf + off, (size_t)(n - off));
                if (w < 0 && errno == EINTR) continue;
                if (w < 0) return FAIL(EXIT_FAILED, "O receive parou: %s", g_strerror(errno));
                off += w;
            }
            total += (guint64)n;
        }
        if (g_get_monotonic_time() - last > 200000) {
            last = g_get_monotonic_time();
            printf("PROGRESS %" G_GUINT64_FORMAT "\n", total);
            if (fflush(stdout) != 0)
                return FAIL(EXIT_FAILED, "A interface foi fechada");
        }
    }
}

static gboolean pipeline(const char *source, const char *parent, const char *destdir,
                         GError **error)
{
    char *send_argv[7] = { BTRFS_BIN, "send", "-q" };
    int i = 3;
    if (parent) { send_argv[i++] = "-p"; send_argv[i++] = (char *)parent; }
    send_argv[i++] = (char *)source;
    send_argv[i] = NULL;
    char *recv_argv[] = { BTRFS_BIN, "receive", "-q", (char *)destdir, NULL };
    char *env[] = { "LC_ALL=C.UTF-8", "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };

    GPid send_pid = 0, recv_pid = 0;
    int send_out = -1, recv_in = -1;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD;
    if (!g_spawn_async_with_pipes("/", recv_argv, env, flags | G_SPAWN_STDOUT_TO_DEV_NULL,
                                  NULL, NULL, &recv_pid, &recv_in, NULL, NULL, error))
        return FALSE;
    /* Se o send não iniciar, fechar o stdin encerra o receive. */
    gboolean ok = g_spawn_async_with_pipes("/", send_argv, env, flags, NULL, NULL,
                                           &send_pid, NULL, &send_out, NULL, error);
    if (ok) ok = relay(send_out, recv_in, error);
    if (!ok && send_pid) { kill(send_pid, SIGTERM); kill(recv_pid, SIGTERM); }
    close(recv_in);
    if (send_out >= 0) close(send_out);

    int send_status = 0, recv_status = 0;
    if (send_pid) waitpid(send_pid, &send_status, 0);
    waitpid(recv_pid, &recv_status, 0);
    if (ok && (!g_spawn_check_wait_status(send_status, NULL) ||
               !g_spawn_check_wait_status(recv_status, NULL)))
        return FAIL(EXIT_FAILED, "btrfs send/receive falhou (veja espaço livre no destino)");
    return ok;
}

/* Remove o que um receive interrompido deixou (sem received_uuid = incompleto). */
static void remove_partial(const char *path)
{
    struct btrfs_util_subvolume_info info;
    static const uint8_t zero[16];
    if (btrfs_util_is_subvolume(path) == BTRFS_UTIL_OK &&
        btrfs_util_subvolume_info(path, 0, &info) == BTRFS_UTIL_OK &&
        !memcmp(info.received_uuid, zero, 16))
        btrfs_util_delete_subvolume(path, 0);
}

static gboolean same_filesystem(const char *a, const char *b)
{
    struct statfs x, y;
    return statfs(a, &x) == 0 && statfs(b, &y) == 0 &&
           !memcmp(&x.f_fsid.__val, &y.f_fsid.__val, sizeof(int));
}

/* Melhor snapshot local cujo conteúdo já existe no destino (envio incremental). */
static SubvolInfo *find_parent(const Ctx *c, const SubvolInfo *s, const char *destdir)
{
    g_autoptr(GHashTable) received = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    struct btrfs_util_subvolume_iterator *it = NULL;
    if (btrfs_util_create_subvolume_iterator(destdir, 0, 0, &it) != BTRFS_UTIL_OK)
        return NULL;
    char *path = NULL;
    struct btrfs_util_subvolume_info info;
    while (btrfs_util_subvolume_iterator_next_info(it, &path, &info) == BTRFS_UTIL_OK) {
        free(path);
        const uint8_t *u = info.received_uuid;
        if (info.flags & 1)
            g_hash_table_add(received, g_strdup_printf(
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
                u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]));
    }
    btrfs_util_destroy_subvolume_iterator(it);

    SubvolInfo *best = NULL;
    for (guint i = 0; i < c->listing->subvols->len; i++) {
        SubvolInfo *p = g_ptr_array_index(c->listing->subvols, i);
        if (p == s || !p->readonly || strcmp(p->origin, s->origin)) continue;
        const char *key = *p->received_uuid ? p->received_uuid : p->uuid;
        if (g_hash_table_contains(received, key) && (!best || p->id > best->id))
            best = p;
    }
    return best;
}

gboolean op_send(Ctx *c, const char *rel, const char *destdir, GError **error)
{
    SubvolInfo *s = ctx_find(c, rel, error);
    if (!s) return FALSE;
    if (!s->readonly)
        return FAIL(EXIT_REFUSED, "Só snapshots somente leitura podem ser enviados");

    char real[PATH_MAX];
    struct statfs fs;
    struct stat st;
    if (!g_path_is_absolute(destdir) || !realpath(destdir, real) ||
        stat(real, &st) != 0 || !S_ISDIR(st.st_mode))
        return FAIL(EXIT_BAD_ARGS, "Destino inválido");
    if (statfs(real, &fs) != 0 || (unsigned long)fs.f_type != BTRFS_SUPER_MAGIC)
        return FAIL(EXIT_UNSUPPORTED, "O destino precisa ser um sistema de arquivos Btrfs");
    if (same_filesystem(real, c->top))
        return FAIL(EXIT_REFUSED, "O destino está no mesmo sistema de arquivos: não é backup");

    g_autofree char *name = g_path_get_basename(s->path);
    g_autofree char *target = g_build_filename(real, name, NULL);
    g_autofree char *sidecar = g_strconcat(target, ".agbara.ini", NULL);
    if (lstat(target, &st) == 0)
        return FAIL(EXIT_REFUSED, "Já existe %s no destino", name);

    SubvolInfo *parent = find_parent(c, s, real);
    g_autofree char *source = abs_in_top(c, s->path);
    g_autofree char *pabs = parent ? abs_in_top(c, parent->path) : NULL;
    printf("MODE %s\n", parent ? "incremental" : "completo");
    fflush(stdout);
    if (!pipeline(source, pabs, real, error)) {
        remove_partial(target);
        return FALSE;
    }

    /* Metadados ao lado do backup, para a importação recuperar origem e data. */
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, "snapshot", "origin", s->origin);
    g_key_file_set_string(kf, "snapshot", "tag", s->tag);
    g_key_file_set_string(kf, "snapshot", "description", s->description);
    g_key_file_set_int64(kf, "snapshot", "created", s->created);
    g_autofree char *data = g_key_file_to_data(kf, NULL, NULL);
    int fd = open(sidecar, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 || write(fd, data, strlen(data)) != (ssize_t)strlen(data))
        g_printerr("Aviso: backup feito, mas os metadados não foram gravados\n");
    if (fd >= 0) close(fd);
    return TRUE;
}

gboolean op_import(Ctx *c, const char *source, GError **error)
{
    char real[PATH_MAX];
    bool ro = false;
    if (!g_path_is_absolute(source) || !realpath(source, real) ||
        btrfs_util_is_subvolume(real) != BTRFS_UTIL_OK ||
        btrfs_util_get_subvolume_read_only(real, &ro) != BTRFS_UTIL_OK || !ro)
        return FAIL(EXIT_BAD_ARGS, "Escolha um snapshot somente leitura");
    if (same_filesystem(real, c->top))
        return FAIL(EXIT_REFUSED, "Esse snapshot já está neste sistema de arquivos");

    g_autofree char *name = g_path_get_basename(real);
    if (!valid_snapshot_name(name))
        return FAIL(EXIT_BAD_ARGS, "Nome de snapshot inválido: %s", name);
    if (!ensure_snapdir(c, error)) return FALSE;

    g_autofree char *rel = g_build_filename(SNAPDIR_NAME, name, NULL);
    g_autofree char *dest = abs_in_top(c, rel);
    g_autofree char *snapdir = abs_in_top(c, SNAPDIR_NAME);
    struct stat st;
    if (lstat(dest, &st) == 0)
        return FAIL(EXIT_REFUSED, "Já existe um snapshot chamado %s", name);

    printf("MODE completo\n");
    fflush(stdout);
    if (!pipeline(real, NULL, snapdir, error)) {
        remove_partial(dest);
        return FALSE;
    }

    if (!ctx_reload(c, error)) return FALSE;
    SubvolInfo *s = ctx_find(c, rel, error);
    if (!s) return FALSE;

    g_autofree char *sidecar = g_strconcat(real, ".agbara.ini", NULL);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (lstat(sidecar, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < 65536 &&
        g_key_file_load_from_file(kf, sidecar, G_KEY_FILE_NONE, NULL)) {
        g_autofree char *origin = g_key_file_get_string(kf, "snapshot", "origin", NULL);
        g_autofree char *tag = g_key_file_get_string(kf, "snapshot", "tag", NULL);
        g_autofree char *desc = g_key_file_get_string(kf, "snapshot", "description", NULL);
        if (origin && valid_rel_path(origin)) { g_free(s->origin); s->origin = g_strdup(origin); }
        g_free(s->tag);         s->tag = sanitize_text(tag, 64);
        g_free(s->description); s->description = sanitize_text(desc, 500);
        gint64 created = g_key_file_get_int64(kf, "snapshot", "created", NULL);
        if (created > 0) s->created = created;
    }
    g_free(s->kind);
    s->kind = g_strdup("imported");
    return meta_write(c, s, error);
}
