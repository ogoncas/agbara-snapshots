/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* common.c - validação, serialização (GKeyFile) e regras puras, sem E/S. */
#include "common.h"
#include <string.h>

G_DEFINE_QUARK(agbara-error-quark, agbara_error)

void subvol_info_free(SubvolInfo *s)
{
    if (!s) return;
    g_free(s->path); g_free(s->uuid); g_free(s->parent_uuid); g_free(s->received_uuid);
    g_free(s->origin); g_free(s->kind); g_free(s->tag); g_free(s->description);
    g_free(s);
}

void listing_free(Listing *l)
{
    if (!l) return;
    g_free(l->fs.device); g_free(l->fs.root_subvol); g_free(l->fs.home_subvol);
    if (l->subvols) g_ptr_array_unref(l->subvols);
    g_free(l);
}

gboolean valid_snapshot_name(const char *name)
{
    if (!name || !*name || strlen(name) > 200 || *name == '.' || *name == '-')
        return FALSE;
    for (const char *p = name; *p; p++)
        if (!g_ascii_isalnum(*p) && !strchr("@._+-", *p))
            return FALSE;
    return TRUE;
}

gboolean valid_rel_path(const char *path)
{
    if (!path || !*path || *path == '/' || strlen(path) >= 4000)
        return FALSE;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p < 0x20 || *p == 0x7f)
            return FALSE;
    g_auto(GStrv) parts = g_strsplit(path, "/", -1);
    for (guint i = 0; parts[i]; i++)
        if (!*parts[i] || !strcmp(parts[i], ".") || !strcmp(parts[i], ".."))
            return FALSE;
    return TRUE;
}

/* Remove caracteres de controle e limita o tamanho sem cortar UTF-8 ao meio. */
char *sanitize_text(const char *text, gsize max_bytes)
{
    g_autofree char *utf8 = g_utf8_make_valid(text ? text : "", -1);
    GString *s = g_string_new(NULL);
    for (const char *p = utf8; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c)) c = ' ';
        if (s->len + (gsize)g_unichar_to_utf8(c, NULL) > max_bytes) break;
        g_string_append_unichar(s, c);
    }
    return g_string_free(s, FALSE);
}

#define SET_STR(g, k, v)  g_key_file_set_string(kf, g, k, (v) ? (v) : "")
#define SET_BOOL(g, k, v) g_key_file_set_boolean(kf, g, k, v)
#define SET_U64(g, k, v)  g_key_file_set_uint64(kf, g, k, v)

char *listing_serialize(const Listing *l)
{
    g_autoptr(GKeyFile) kf = g_key_file_new();

    SET_STR("fs", "device", l->fs.device);
    SET_U64("fs", "size", l->fs.size);
    SET_U64("fs", "used", l->fs.used);
    SET_U64("fs", "free", l->fs.free_est);
    SET_STR("fs", "root", l->fs.root_subvol);
    SET_STR("fs", "home", l->fs.home_subvol);
    SET_BOOL("fs", "pending_reboot", l->fs.pending_reboot);
    SET_BOOL("fs", "boot_separate", l->fs.boot_separate);

    for (guint i = 0; i < l->subvols->len; i++) {
        const SubvolInfo *s = g_ptr_array_index(l->subvols, i);
        char g[32];
        g_snprintf(g, sizeof g, "sv%u", i);
        SET_U64(g, "id", s->id);
        SET_STR(g, "path", s->path);
        SET_STR(g, "uuid", s->uuid);
        SET_STR(g, "parent_uuid", s->parent_uuid);
        SET_STR(g, "received_uuid", s->received_uuid);
        SET_STR(g, "origin", s->origin);
        SET_STR(g, "kind", s->kind);
        SET_STR(g, "tag", s->tag);
        SET_STR(g, "description", s->description);
        g_key_file_set_int64(kf, g, "created", s->created);
        SET_BOOL(g, "readonly", s->readonly);
        SET_BOOL(g, "mounted", s->mounted);
        SET_BOOL(g, "default", s->is_default);
        SET_BOOL(g, "protected", s->protected_);
        SET_BOOL(g, "snapshot", s->snapshot);
        SET_BOOL(g, "nested", s->has_nested);
        SET_BOOL(g, "boot", s->has_boot);
    }
    return g_key_file_to_data(kf, NULL, NULL);
}

static char *get_str(GKeyFile *kf, const char *g, const char *k)
{
    char *v = g_key_file_get_string(kf, g, k, NULL);
    return v ? v : g_strdup("");
}

Listing *listing_parse(const char *data, GError **error)
{
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_data(kf, data, (gsize)-1, G_KEY_FILE_NONE, error))
        return NULL;
    if (!g_key_file_has_group(kf, "fs")) {
        g_set_error_literal(error, AGBARA_ERROR, EXIT_FAILED,
                            "Resposta inválida do helper");
        return NULL;
    }

    Listing *l = g_new0(Listing, 1);
    l->subvols = g_ptr_array_new_with_free_func((GDestroyNotify)subvol_info_free);
    l->fs.device         = get_str(kf, "fs", "device");
    l->fs.size           = g_key_file_get_uint64(kf, "fs", "size", NULL);
    l->fs.used           = g_key_file_get_uint64(kf, "fs", "used", NULL);
    l->fs.free_est       = g_key_file_get_uint64(kf, "fs", "free", NULL);
    l->fs.root_subvol    = get_str(kf, "fs", "root");
    l->fs.home_subvol    = get_str(kf, "fs", "home");
    l->fs.pending_reboot = g_key_file_get_boolean(kf, "fs", "pending_reboot", NULL);
    l->fs.boot_separate  = g_key_file_get_boolean(kf, "fs", "boot_separate", NULL);

    g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
    for (guint i = 0; groups[i]; i++) {
        const char *g = groups[i];
        if (!g_str_has_prefix(g, "sv")) continue;
        SubvolInfo *s = g_new0(SubvolInfo, 1);
        s->id            = g_key_file_get_uint64(kf, g, "id", NULL);
        s->path          = get_str(kf, g, "path");
        s->uuid          = get_str(kf, g, "uuid");
        s->parent_uuid   = get_str(kf, g, "parent_uuid");
        s->received_uuid = get_str(kf, g, "received_uuid");
        s->origin        = get_str(kf, g, "origin");
        s->kind          = get_str(kf, g, "kind");
        s->tag           = get_str(kf, g, "tag");
        s->description   = get_str(kf, g, "description");
        s->created       = g_key_file_get_int64(kf, g, "created", NULL);
        s->readonly      = g_key_file_get_boolean(kf, g, "readonly", NULL);
        s->mounted       = g_key_file_get_boolean(kf, g, "mounted", NULL);
        s->is_default    = g_key_file_get_boolean(kf, g, "default", NULL);
        s->protected_    = g_key_file_get_boolean(kf, g, "protected", NULL);
        s->snapshot      = g_key_file_get_boolean(kf, g, "snapshot", NULL);
        s->has_nested    = g_key_file_get_boolean(kf, g, "nested", NULL);
        s->has_boot      = g_key_file_get_boolean(kf, g, "boot", NULL);
        g_ptr_array_add(l->subvols, s);
    }
    return l;
}

static int newest_first(gconstpointer a, gconstpointer b)
{
    const SubvolInfo *x = *(SubvolInfo *const *)a, *y = *(SubvolInfo *const *)b;
    if (x->created != y->created) return x->created < y->created ? 1 : -1;
    return x->id < y->id ? 1 : (x->id > y->id ? -1 : 0);
}

GPtrArray *retention_candidates(const GPtrArray *subvols, const char *kind, guint keep)
{
    g_autoptr(GPtrArray) pool = g_ptr_array_new();
    for (guint i = 0; i < subvols->len; i++) {
        SubvolInfo *s = g_ptr_array_index(subvols, i);
        if (s->snapshot && !strcmp(s->kind, kind) &&
            g_str_has_prefix(s->path, SNAPDIR_NAME "/"))
            g_ptr_array_add(pool, s);
    }
    g_ptr_array_sort(pool, newest_first);

    GPtrArray *out = g_ptr_array_new();
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < pool->len; i++) {
        SubvolInfo *s = g_ptr_array_index(pool, i);
        guint n = GPOINTER_TO_UINT(g_hash_table_lookup(seen, s->origin)) + 1;
        g_hash_table_insert(seen, s->origin, GUINT_TO_POINTER(n));
        if (n > keep && !s->protected_ && !s->mounted && !s->is_default && !s->has_nested)
            g_ptr_array_add(out, s);
    }
    return out;
}

static gboolean usage_field(const char *out, const char *label, guint64 *value)
{
    g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
        const char *p = g_strstrip(lines[i]);
        if (g_str_has_prefix(p, label)) {
            char *end = NULL;
            p += strlen(label);
            *value = g_ascii_strtoull(p, &end, 10);
            return end != p;
        }
    }
    return FALSE;
}

gboolean parse_fs_usage(const char *out, guint64 *size, guint64 *used, guint64 *free_est)
{
    return usage_field(out, "Device size:", size) &&
           usage_field(out, "Used:", used) &&
           usage_field(out, "Free (estimated):", free_est);
}
