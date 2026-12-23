/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* boot.c - cópia, restauração de /boot e regeneração do GRUB. */
#define _GNU_SOURCE
#include "boot.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define BOOT_DIR_NAME ".agbara-boot"
#define CHROOT_DIR    "/run/agbara-snapshots/chroot"
#define GRUB_MENU_BIN "/usr/libexec/agbara-snapshots-grub"
#define FAIL(code, ...) \
    (g_set_error(error, AGBARA_ERROR, code, __VA_ARGS__), FALSE)

/* "vmlinuz-6.12" -> "6.12"; NULL para arquivos que não são de um kernel. */
static const char *kernel_version(const char *name)
{
    static const char *const prefixes[] = { "vmlinuz-", "initrd.img-", "config-", "System.map-" };
    if (strstr(name, ".dpkg-") || g_str_has_suffix(name, ".bak") ||
        g_str_has_suffix(name, ".old-dkms"))
        return NULL;
    for (guint i = 0; i < G_N_ELEMENTS(prefixes); i++)
        if (g_str_has_prefix(name, prefixes[i]))
            return name + strlen(prefixes[i]);
    return NULL;
}

/* Nomes dos arquivos regulares de kernel em `dir`. */
static GPtrArray *kernel_files(const char *dir)
{
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) return out;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        g_autofree char *path = g_build_filename(dir, name, NULL);
        struct stat st;
        if (kernel_version(name) && lstat(path, &st) == 0 && S_ISREG(st.st_mode))
            g_ptr_array_add(out, g_strdup(name));
    }
    g_dir_close(d);
    return out;
}

static gboolean has_modules(const char *root, const char *version)
{
    g_autofree char *dep = g_build_filename(root, "usr/lib/modules", version, "modules.dep", NULL);
    struct stat st;
    return lstat(dep, &st) == 0;
}

static gboolean same_content(const char *a, const char *b)
{
    g_autoptr(GMappedFile) x = g_mapped_file_new(a, FALSE, NULL);
    g_autoptr(GMappedFile) y = g_mapped_file_new(b, FALSE, NULL);
    if (!x || !y || g_mapped_file_get_length(x) != g_mapped_file_get_length(y)) return FALSE;
    gsize n = g_mapped_file_get_length(x);
    return n == 0 || !memcmp(g_mapped_file_get_contents(x), g_mapped_file_get_contents(y), n);
}

/* Cópia via arquivo temporário + rename: o destino nunca fica pela metade. */
static gboolean copy_file(const char *from, const char *to, GError **error)
{
    g_autofree char *tmp = g_strconcat(to, ".agbara-new", NULL);
    int in = open(from, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    int out = in < 0 ? -1 : open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    gboolean ok = out >= 0;
    static char buf[1 << 17];
    ssize_t n = 0;
    while (ok && (n = read(in, buf, sizeof buf)) > 0)
        for (ssize_t off = 0; ok && off < n;) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) ok = errno == EINTR;
            else off += w;
        }
    struct stat st;
    if (ok && n == 0 && fstat(in, &st) == 0) {
        if (fchmod(out, st.st_mode & 0777) != 0) g_debug("fchmod não suportado");
        ok = fsync(out) == 0 && rename(tmp, to) == 0;
    } else {
        ok = FALSE;
    }
    int err = errno;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    if (!ok) {
        unlink(tmp);
        return FAIL(EXIT_FAILED, "Falha ao copiar %s: %s", from, g_strerror(err));
    }
    return TRUE;
}

static char *backup_dir(const Ctx *c, const char *uuid)
{
    return g_build_filename(c->top, SNAPDIR_NAME, BOOT_DIR_NAME, uuid, NULL);
}

gboolean boot_has_backup(const Ctx *c, const char *uuid)
{
    g_autofree char *dir = backup_dir(c, uuid);
    return *uuid && g_file_test(dir, G_FILE_TEST_IS_DIR);
}

static void remove_flat_dir(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) return;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        g_autofree char *path = g_build_filename(dir, name, NULL);
        unlink(path);
    }
    g_dir_close(d);
    rmdir(dir);
}

void boot_remove(const Ctx *c, const char *uuid)
{
    g_autofree char *dir = backup_dir(c, uuid);
    if (*uuid) remove_flat_dir(dir);
}

/* Liga a um arquivo idêntico de outro backup: os backups nunca são alterados. */
static gboolean link_identical(const char *base, const char *name, const char *src,
                               const char *dest)
{
    GDir *d = g_dir_open(base, 0, NULL);
    if (!d) return FALSE;
    const char *other;
    gboolean linked = FALSE;
    while (!linked && (other = g_dir_read_name(d))) {
        g_autofree char *cand = g_build_filename(base, other, name, NULL);
        linked = same_content(cand, src) && link(cand, dest) == 0;
    }
    g_dir_close(d);
    return linked;
}

gboolean boot_save(const Ctx *c, const char *uuid, GError **error)
{
    g_autofree char *boot = g_build_filename(c->sysroot, "boot", NULL);
    g_autofree char *base = g_build_filename(c->top, SNAPDIR_NAME, BOOT_DIR_NAME, NULL);
    g_autofree char *dir = backup_dir(c, uuid);
    g_autofree char *tmp = g_strconcat(dir, ".tmp", NULL);
    g_autoptr(GPtrArray) files = kernel_files(boot);
    if (!files->len)
        return FAIL(EXIT_FAILED, "Nenhum kernel encontrado em /boot");
    remove_flat_dir(tmp);
    if (g_mkdir_with_parents(tmp, 0700) != 0)
        return FAIL(EXIT_FAILED, "Não foi possível criar o backup de /boot: %s", g_strerror(errno));
    for (guint i = 0; i < files->len; i++) {
        const char *name = g_ptr_array_index(files, i);
        g_autofree char *from = g_build_filename(boot, name, NULL);
        g_autofree char *to = g_build_filename(tmp, name, NULL);
        if (!link_identical(base, name, from, to) && !copy_file(from, to, error)) {
            remove_flat_dir(tmp);
            return FALSE;
        }
    }
    remove_flat_dir(dir);
    if (rename(tmp, dir) != 0)
        return FAIL(EXIT_FAILED, "Backup de /boot: %s", g_strerror(errno));
    return TRUE;
}

gboolean boot_check(const Ctx *c, const char *root, const char *uuid, GError **error)
{
    g_autofree char *boot = g_build_filename(c->sysroot, "boot", NULL);
    g_autofree char *dir = backup_dir(c, uuid);
    g_autofree char *grub = g_build_filename(root, "usr/sbin/update-grub", NULL);
    if (!g_file_test(grub, G_FILE_TEST_EXISTS))
        return FAIL(EXIT_UNSUPPORTED, "O snapshot não tem update-grub; não sei atualizar o boot");

    g_autoptr(GPtrArray) now = kernel_files(boot);
    g_autoptr(GPtrArray) saved = boot_has_backup(c, uuid) ? kernel_files(dir) : NULL;
    g_autoptr(GHashTable) kernels = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GHashTable) initrds = g_hash_table_new(g_str_hash, g_str_equal);
    guint64 need = 0, stale = 0;

    for (int pass = 0; pass < 2; pass++) {
        GPtrArray *list = pass ? saved : now;
        for (guint i = 0; list && i < list->len; i++) {
            const char *name = g_ptr_array_index(list, i);
            const char *ver = kernel_version(name);
            g_autofree char *path = g_build_filename(pass ? dir : boot, name, NULL);
            struct stat st;
            if (lstat(path, &st) != 0) continue;
            if (!has_modules(root, ver)) {
                if (!pass) stale += (guint64)st.st_size;
                continue;
            }
            if (g_str_has_prefix(name, "vmlinuz-")) g_hash_table_add(kernels, (gpointer)ver);
            if (g_str_has_prefix(name, "initrd.img-")) g_hash_table_add(initrds, (gpointer)ver);
            g_autofree char *current = g_build_filename(boot, name, NULL);
            if (pass && !same_content(path, current)) need += (guint64)st.st_size;
        }
    }

    gboolean bootable = FALSE;
    GHashTableIter it;
    gpointer ver;
    g_hash_table_iter_init(&it, kernels);
    while (g_hash_table_iter_next(&it, &ver, NULL))
        bootable = bootable || g_hash_table_contains(initrds, ver);
    if (!bootable)
        return FAIL(EXIT_REFUSED, "Nenhum kernel disponível combina com os módulos deste snapshot "
                    "e não há cópia de /boot para ele. Nada foi alterado.");

    struct statvfs fs;
    if (statvfs(boot, &fs) != 0)
        return FAIL(EXIT_FAILED, "statvfs /boot: %s", g_strerror(errno));
    if (need > (guint64)fs.f_bavail * fs.f_frsize + stale)
        return FAIL(EXIT_REFUSED, "Espaço insuficiente em /boot. Nada foi alterado.");
    return TRUE;
}

gboolean boot_apply(const Ctx *c, const char *root, const char *uuid, GError **error)
{
    g_autofree char *boot = g_build_filename(c->sysroot, "boot", NULL);
    g_autofree char *dir = backup_dir(c, uuid);

    /* Primeiro libera espaço: tudo que sai já está no backup "pré-restauração". */
    g_autoptr(GPtrArray) now = kernel_files(boot);
    for (guint i = 0; i < now->len; i++) {
        const char *name = g_ptr_array_index(now, i);
        g_autofree char *path = g_build_filename(boot, name, NULL);
        if (!has_modules(root, kernel_version(name)) && unlink(path) != 0)
            return FAIL(EXIT_FAILED, "Não foi possível remover %s: %s", path, g_strerror(errno));
    }
    if (boot_has_backup(c, uuid)) {
        g_autoptr(GPtrArray) saved = kernel_files(dir);
        for (guint i = 0; i < saved->len; i++) {
            const char *name = g_ptr_array_index(saved, i);
            if (!has_modules(root, kernel_version(name))) continue;
            g_autofree char *from = g_build_filename(dir, name, NULL);
            g_autofree char *to = g_build_filename(boot, name, NULL);
            if (!same_content(from, to) && !copy_file(from, to, error)) return FALSE;
        }
    }
    sync();
    return TRUE;
}

gboolean boot_update_grub(const Ctx *c, const char *subvol, GError **error)
{
    g_autofree char *opts = g_strdup_printf("subvol=%s", subvol);
    g_autofree char *boot = g_build_filename(c->sysroot, "boot", NULL);
    /* Montado pelo nome, para o grub-mkconfig escrever rootflags=subvol=@. */
    if (g_mkdir_with_parents(CHROOT_DIR, 0700) != 0 ||
        mount(c->listing->fs.device, CHROOT_DIR, "btrfs", 0, opts) != 0)
        return FAIL(EXIT_FAILED, "Não foi possível montar o sistema restaurado: %s",
                    g_strerror(errno));

    const char *const binds[][2] = {
        { "/dev", CHROOT_DIR "/dev" }, { "/proc", CHROOT_DIR "/proc" },
        { "/sys", CHROOT_DIR "/sys" }, { "/run", CHROOT_DIR "/run" },
        { boot, CHROOT_DIR "/boot" },
    };
    gboolean ok = TRUE;
    for (guint i = 0; ok && i < G_N_ELEMENTS(binds); i++)
        if (mount(binds[i][0], binds[i][1], NULL, MS_BIND | MS_REC, NULL) != 0)
            ok = FAIL(EXIT_FAILED, "Montagem de %s: %s", binds[i][1], g_strerror(errno));

    if (ok) {
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = { "/usr/sbin/update-grub", NULL };
            char *env[] = { "LC_ALL=C.UTF-8", "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };
            /* A saída do update-grub não pode se misturar ao protocolo. */
            int null = open("/dev/null", O_WRONLY);
            if (null >= 0) { dup2(null, 1); dup2(null, 2); }
            if (chroot(CHROOT_DIR) == 0 && chdir("/") == 0) execve(argv[0], argv, env);
            _exit(127);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid ||
            !WIFEXITED(status) || WEXITSTATUS(status) != 0)
            ok = FAIL(EXIT_FAILED, "update-grub falhou no sistema restaurado");
    }
    umount2(CHROOT_DIR, MNT_DETACH);
    return ok;
}

gboolean boot_set_writable(const Ctx *c, gboolean on, GError **error)
{
    g_autofree char *boot = g_build_filename(c->sysroot, "boot", NULL);
    if (mount(NULL, boot, NULL, MS_REMOUNT | (on ? 0 : MS_RDONLY), NULL) != 0)
        return FAIL(EXIT_FAILED, "Não foi possível remontar /boot: %s", g_strerror(errno));
    return TRUE;
}

void boot_refresh_menu(const Ctx *c)
{
    const char *bin = GRUB_MENU_BIN;
#ifdef AGBARA_TESTING
    bin = g_getenv("AGBARA_GRUB_MENU");
#endif
    if (!bin || access(bin, X_OK) != 0) return;
    gboolean remount = c->snapshot_boot && c->listing->fs.boot_separate;
    if (remount && !boot_set_writable(c, TRUE, NULL)) return;

    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)bin, NULL };
        char *env[] = { "LC_ALL=C.UTF-8", "PATH=/usr/sbin:/usr/bin:/sbin:/bin",
#ifdef AGBARA_TESTING
                        g_strdup_printf("AGBARA_ROOT=%s", c->sysroot),
#endif
                        NULL };
        /* A saída não pode se misturar ao protocolo. */
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0) { dup2(null, 1); dup2(null, 2); }
        execve(argv[0], argv, env);
        _exit(127);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        g_printerr("Aviso: o menu de snapshots do GRUB não foi atualizado\n");
    if (remount) boot_set_writable(c, FALSE, NULL);
}
