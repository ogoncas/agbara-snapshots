/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
#include "common.h"
#include <string.h>

static void t_names(void)
{
    g_assert_true(valid_snapshot_name("snap-20261222_1.a@b+c"));
    const char *bad[] = { "", ".x", "-rf", "a/b", "a b", "a;rm", "$(id)", "..", "á" };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++)
        g_assert_false(valid_snapshot_name(bad[i]));
    g_assert_true(valid_rel_path("@snapshots/a b"));
    const char *bp[] = { "/etc", "a/../b", "a//b", "a/", ".", "a\nb", "" };
    for (guint i = 0; i < G_N_ELEMENTS(bp); i++)
        g_assert_false(valid_rel_path(bp[i]));
}

static void t_usage(void)
{
    guint64 a, b, c;
    g_assert_true(parse_fs_usage("Overall:\n    Device size:\t 1000\n    Used:\t\t 200\n"
                                 "    Free (estimated):\t 700\t(min: 600)\n", &a, &b, &c));
    g_assert_cmpuint(a, ==, 1000);
    g_assert_cmpuint(b, ==, 200);
    g_assert_cmpuint(c, ==, 700);
    g_assert_false(parse_fs_usage("lixo", &a, &b, &c));
}

static SubvolInfo *mk(int id, const char *origin, gboolean prot)
{
    SubvolInfo *s = g_new0(SubvolInfo, 1);
    s->id = (guint64)id;
    s->created = id;
    s->path = g_strdup_printf("@snapshots/s%d", id);
    s->origin = g_strdup(origin);
    s->kind = g_strdup("manual");
    s->tag = g_strdup("");
    s->description = g_strdup("linha1; \"aspas\" \\ fim ");
    s->uuid = g_strdup("u"); s->parent_uuid = g_strdup(""); s->received_uuid = g_strdup("");
    s->snapshot = s->readonly = TRUE;
    s->protected_ = prot;
    return s;
}

static void t_retention_and_roundtrip(void)
{
    Listing *l = g_new0(Listing, 1);
    l->fs.device = g_strdup("/dev/x");
    l->fs.root_subvol = g_strdup("@");
    l->fs.home_subvol = g_strdup("");
    l->subvols = g_ptr_array_new_with_free_func((GDestroyNotify)subvol_info_free);
    g_ptr_array_add(l->subvols, mk(1, "@", TRUE));
    g_ptr_array_add(l->subvols, mk(2, "@", FALSE));
    g_ptr_array_add(l->subvols, mk(3, "@", FALSE));
    g_ptr_array_add(l->subvols, mk(4, "@home", FALSE));

    g_autoptr(GPtrArray) c = retention_candidates(l->subvols, "manual", 1);
    g_assert_cmpuint(c->len, ==, 1);       /* só o s2: s1 protegido, s3 e s4 recentes */
    g_assert_cmpuint(((SubvolInfo *)c->pdata[0])->id, ==, 2);

    g_autofree char *text = listing_serialize(l);
    g_autoptr(GError) e = NULL;
    Listing *m = listing_parse(text, &e);
    g_assert_no_error(e);
    g_assert_cmpuint(m->subvols->len, ==, 4);
    g_assert_cmpstr(((SubvolInfo *)m->subvols->pdata[0])->description, ==,
                    "linha1; \"aspas\" \\ fim ");
    listing_free(l);
    listing_free(m);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/validacao", t_names);
    g_test_add_func("/uso", t_usage);
    g_test_add_func("/retencao-e-serializacao", t_retention_and_roundtrip);
    return g_test_run();
}
