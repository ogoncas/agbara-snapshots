/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* dialogs.c - diálogos de confirmação e montagem dos comandos. */
#include "ui.h"
#include <string.h>

/* Depois de qualquer operação (mesmo com erro) a lista é relida. */
static void refresh_after(const char *o, const char *w, const GError *e, gpointer data)
{
    (void)o; (void)w;
    /* Autenticação cancelada: não pede a senha de novo. */
    if (!e || (e->code != 126 && e->code != 127)) ui_refresh(data);
}

static gboolean confirm(App *app, const char *title, const char *detail,
                        const char *ok_label, gboolean destructive)
{
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(app->window), GTK_DIALOG_MODAL,
        destructive ? GTK_MESSAGE_WARNING : GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
    gtk_dialog_add_button(GTK_DIALOG(d), "Cancelar", GTK_RESPONSE_CANCEL);
    GtkWidget *ok = gtk_dialog_add_button(GTK_DIALOG(d), ok_label, GTK_RESPONSE_ACCEPT);
    gtk_style_context_add_class(gtk_widget_get_style_context(ok),
                                destructive ? "destructive-action" : "suggested-action");
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
    gboolean yes = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT;
    gtk_widget_destroy(d);
    return yes;
}

static void grid_row(GtkWidget *grid, int row, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    gtk_widget_set_hexpand(w, TRUE);
    gtk_grid_attach(GTK_GRID(grid), w, 1, row, 1, 1);
}

/* Só o essencial à vista; nome, etiqueta e modo ficam em "Opções avançadas". */
void action_create(App *app)
{
    GtkWidget *d = gtk_dialog_new_with_buttons("Criar snapshot", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL,
        "Cancelar", GTK_RESPONSE_CANCEL, "Criar", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
    gtk_window_set_default_size(GTK_WINDOW(d), 420, -1);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);

    GtkWidget *grid = gtk_grid_new(), *advanced = gtk_grid_new();
    GtkWidget *grids[] = { grid, advanced };
    for (int i = 0; i < 2; i++) {
        gtk_grid_set_row_spacing(GTK_GRID(grids[i]), 8);
        gtk_grid_set_column_spacing(GTK_GRID(grids[i]), 10);
    }

    GtkWidget *source = gtk_combo_box_text_new();
    const FsInfo *fs = &app->listing->fs;
    for (guint i = 0; i < app->listing->subvols->len; i++) {
        SubvolInfo *s = g_ptr_array_index(app->listing->subvols, i);
        if (s->snapshot || !strcmp(s->path, SNAPDIR_NAME))
            continue;
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(source), s->path,
                                  ui_origin_name(app, s->path));
    }
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(source), fs->root_subvol))
        gtk_combo_box_set_active(GTK_COMBO_BOX(source), 0);

    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autofree char *suggest = g_date_time_format(now, "snap-%Y%m%d-%H%M%S");
    GtkWidget *name = gtk_entry_new(), *tag = gtk_entry_new(), *desc = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(name), suggest);
    gtk_entry_set_max_length(GTK_ENTRY(name), 200);
    gtk_entry_set_max_length(GTK_ENTRY(tag), 32);
    gtk_entry_set_max_length(GTK_ENTRY(desc), 200);
    gtk_entry_set_placeholder_text(GTK_ENTRY(desc), "Ex.: antes de instalar o driver");
    gtk_entry_set_activates_default(GTK_ENTRY(name), TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(tag), TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(desc), TRUE);
    GtkWidget *rw = gtk_check_button_new_with_label("Permitir alterações no snapshot");

    grid_row(grid, 0, "O que salvar", source);
    grid_row(grid, 1, "Descrição", desc);
    grid_row(advanced, 0, "Nome", name);
    grid_row(advanced, 1, "Etiqueta", tag);
    gtk_grid_attach(GTK_GRID(advanced), rw, 1, 2, 1, 1);
    GtkWidget *expander = gtk_expander_new("Opções avançadas");
    gtk_widget_set_margin_top(advanced, 8);
    gtk_container_add(GTK_CONTAINER(expander), advanced);
    gtk_container_add(GTK_CONTAINER(box), grid);
    gtk_container_add(GTK_CONTAINER(box), expander);
    gtk_widget_show_all(d);
    gtk_widget_grab_focus(desc);

    while (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        const char *src = gtk_combo_box_get_active_id(GTK_COMBO_BOX(source));
        const char *n = gtk_entry_get_text(GTK_ENTRY(name));
        if (!src || !valid_snapshot_name(n)) {
            ui_message(app, GTK_MESSAGE_ERROR, "Nome inválido",
                       "O nome aceita letras sem acento, números e @ . _ + -, "
                       "e não pode começar com ponto ou hífen.");
            continue;
        }
        const char *args[] = { "create", src, n,
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rw)) ? "rw" : "ro",
            gtk_entry_get_text(GTK_ENTRY(tag)), gtk_entry_get_text(GTK_ENTRY(desc)), NULL };
        ui_run(app, args, "Criando snapshot…", FALSE, refresh_after);
        break;
    }
    gtk_widget_destroy(d);
}

void action_details(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    if (sel->len != 1) return;
    const SubvolInfo *s = g_ptr_array_index(sel, 0);
    g_autofree char *date = ui_format_date(s->created);
    g_autofree char *id = g_strdup_printf("%" G_GUINT64_FORMAT, s->id);
    const char *rows[][2] = {
        { "Caminho", s->path },
        { "Conteúdo", ui_origin_name(app, s->snapshot ? s->origin : s->path) },
        { "Criado em", date },
        { "Descrição", s->description },
        { "Etiqueta", s->tag },
        { "Acesso", s->readonly ? "Somente leitura" : "Gravável" },
        { "Kernel salvo", s->has_boot ? "Sim" : "Não" },
        { "ID", id },
        { "UUID", s->uuid },
    };

    GtkWidget *d = gtk_dialog_new_with_buttons("Detalhes", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL, "Fechar", GTK_RESPONSE_CLOSE, NULL);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        GtkWidget *v = gtk_label_new(*rows[i][1] ? rows[i][1] : "—");
        gtk_label_set_xalign(GTK_LABEL(v), 0);
        gtk_label_set_selectable(GTK_LABEL(v), TRUE);
        gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
        gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
        /* Sem largura mínima, o GTK calcula a altura como se cada linha fosse estreitíssima. */
        gtk_label_set_width_chars(GTK_LABEL(v), 40);
        gtk_label_set_max_width_chars(GTK_LABEL(v), 40);
        grid_row(grid, (int)i, rows[i][0], v);
    }
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), grid);
    gtk_window_set_resizable(GTK_WINDOW(d), FALSE);
    gtk_widget_show_all(d);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static void delete_paths(App *app, GPtrArray *items, const char *title, const char *intro)
{
    GString *msg = g_string_new(intro);
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    guint recent = 0;
    g_autoptr(GPtrArray) argv = g_ptr_array_new();
    g_ptr_array_add(argv, (gpointer)"delete");
    for (guint i = 0; i < items->len; i++) {
        SubvolInfo *s = g_ptr_array_index(items, i);
        g_ptr_array_add(argv, s->path);
        if (now - s->created < 24 * 3600) recent++;
        if (i < 12) g_string_append_printf(msg, "\n• %s", s->path);
    }
    g_ptr_array_add(argv, NULL);
    if (items->len > 12) g_string_append_printf(msg, "\n… e mais %u", items->len - 12);
    if (recent)
        g_string_append_printf(msg, "\n\nATENÇÃO: %u criado(s) nas últimas 24 horas.", recent);
    g_string_append(msg, "\n\nA exclusão não pode ser desfeita. O espaço é liberado em segundo plano.");

    if (confirm(app, title, msg->str, "Excluir", TRUE))
        ui_run(app, (const char *const *)argv->pdata, "Excluindo…", FALSE, refresh_after);
    g_string_free(msg, TRUE);
}

void action_delete(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    if (sel->len) delete_paths(app, sel, "Excluir definitivamente?", "Serão excluídos:");
}

void action_protect(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    if (sel->len != 1) return;
    SubvolInfo *s = g_ptr_array_index(sel, 0);
    const char *args[] = { "protect", s->path, s->protected_ ? "off" : "on", NULL };
    ui_run(app, args, "Atualizando proteção…", FALSE, refresh_after);
}

static void restore_done(const char *o, const char *w, const GError *e, gpointer data)
{
    App *app = data;
    if (e) { refresh_after(o, w, e, app); return; }
    if (confirm(app, "Restauração concluída",
                "Reinicie agora para usar o sistema restaurado. O que for gravado até lá "
                "ficará apenas no snapshot \"pré-restauração\".", "Reiniciar agora", FALSE)) {
        g_autoptr(GError) err = NULL;
        if (!g_spawn_command_line_async("systemctl reboot", &err))
            ui_message(app, GTK_MESSAGE_ERROR, "Não foi possível reiniciar", err->message);
    }
    ui_refresh(app);
}

void action_restore(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    if (sel->len != 1) return;
    SubvolInfo *s = g_ptr_array_index(sel, 0);
    const FsInfo *fs = &app->listing->fs;
    gboolean is_root = !strcmp(s->origin, fs->root_subvol);

    g_autofree char *when = ui_format_date(s->created);
    GString *msg = g_string_new(NULL);
    g_string_append_printf(msg,
        "%s voltará ao estado salvo em \"%s\".\n\n"
        "O estado atual é guardado, então dá para desfazer. "
        "A mudança vale depois de reiniciar.",
        is_root ? "O sistema" : "Sua pasta de arquivos pessoais", when);
    if (is_root && *fs->home_subvol)
        g_string_append(msg, "\n\nSeus arquivos pessoais não são alterados.");
    if (is_root && fs->boot_separate && s->has_boot)
        g_string_append(msg, "\n\nO kernel e o initrd guardados com este snapshot voltam para "
                             "/boot e o GRUB é atualizado.");
    else if (is_root && fs->boot_separate)
        g_string_append(msg, "\n\nATENÇÃO: este snapshot não tem cópia de /boot. Só será "
            "restaurado se um kernel atual em /boot tiver módulos nele; os outros kernels "
            "saem de /boot (ficam guardados na pré-restauração).");
    if (!is_root)
        g_string_append(msg, "\n\nFeche os programas: arquivos salvos até o reinício não "
                             "aparecerão no /home restaurado.");

    if (confirm(app, "Restaurar este snapshot?", msg->str, "Restaurar", TRUE)) {
        const char *args[] = { "rollback", s->path, s->origin, NULL };
        ui_run(app, args, "Restaurando…", FALSE, restore_done);
    }
    g_string_free(msg, TRUE);
}

static char *choose_folder(App *app, const char *title)
{
    GtkFileChooserNative *fc = gtk_file_chooser_native_new(title, GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Selecionar", "Cancelar");
    char *path = NULL;
    if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT)
        path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
    g_object_unref(fc);
    return path;
}

static void transfer_done(const char *out, const char *w, const GError *e, gpointer data)
{
    App *app = data;
    if (!e)
        ui_message(app, GTK_MESSAGE_INFO, "Transferência concluída",
                   strstr(out, "MODE incremental") ? "Envio incremental." : "Envio completo.");
    refresh_after(out, w, e, app);
}

void action_send(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    if (sel->len != 1) return;
    g_autofree char *path = g_strdup(((SubvolInfo *)g_ptr_array_index(sel, 0))->path);
    g_autofree char *dest = choose_folder(app, "Pasta de destino (em um disco Btrfs)");
    if (!dest) return;
    const char *args[] = { "send", path, dest, NULL };
    ui_run(app, args, "Enviando backup…", TRUE, transfer_done);
}

void action_import(App *app)
{
    g_autofree char *src = choose_folder(app, "Escolha a pasta do snapshot no backup");
    if (!src) return;
    const char *args[] = { "import", src, NULL };
    ui_run(app, args, "Importando backup…", TRUE, transfer_done);
}

static void du_done(const char *out, const char *w, const GError *e, gpointer data)
{
    App *app = data;
    (void)w;
    if (e) return;
    GString *msg = g_string_new(NULL);
    g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
    for (guint i = 0; lines[i] && *lines[i]; i++) {
        g_auto(GStrv) f = g_strsplit(lines[i], "\t", 3);
        if (g_strv_length(f) != 3) continue;
        g_autofree char *excl = g_format_size_full(g_ascii_strtoull(f[0], NULL, 10),
                                                   G_FORMAT_SIZE_IEC_UNITS);
        g_autofree char *tot = g_format_size_full(g_ascii_strtoull(f[1], NULL, 10),
                                                  G_FORMAT_SIZE_IEC_UNITS);
        if (i < 20)
            g_string_append_printf(msg, "%s\n   exclusivo: %s · total: %s\n", f[2], excl, tot);
    }
    g_string_append(msg, "\n\"Exclusivo\" é o mínimo liberado ao excluir só aquele item. "
                         "Dados compartilhados entre snapshots só são liberados quando todos saem.");
    ui_message(app, GTK_MESSAGE_INFO, "Uso de espaço", msg->str);
    g_string_free(msg, TRUE);
}

void action_du(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    if (!sel->len) return;
    g_autoptr(GPtrArray) argv = g_ptr_array_new();
    g_ptr_array_add(argv, (gpointer)"du");
    for (guint i = 0; i < sel->len; i++)
        g_ptr_array_add(argv, ((SubvolInfo *)g_ptr_array_index(sel, i))->path);
    g_ptr_array_add(argv, NULL);
    ui_run(app, (const char *const *)argv->pdata, "Calculando (pode demorar)…", FALSE, du_done);
}

void action_retention(App *app)
{
    GtkWidget *d = gtk_dialog_new_with_buttons("Limpeza por retenção", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL,
        "Cancelar", GTK_RESPONSE_CANCEL, "Ver o que sai", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    GtkWidget *l = gtk_label_new("Manter os N snapshots manuais mais recentes de cada origem.\n"
                                 "Protegidos, importados e pré-restauração nunca entram.");
    GtkWidget *spin = gtk_spin_button_new_with_range(1, 500, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), 10);
    gtk_widget_set_halign(spin, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), spin, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
    gtk_widget_show_all(d);
    int response = gtk_dialog_run(GTK_DIALOG(d));
    int keep = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin));
    gtk_widget_destroy(d);
    if (response != GTK_RESPONSE_ACCEPT) return;

    g_autoptr(GPtrArray) old = retention_candidates(app->listing->subvols, "manual", (guint)keep);
    if (!old->len)
        ui_message(app, GTK_MESSAGE_INFO, "Nada a limpar", NULL);
    else
        delete_paths(app, old, "Aplicar retenção?",
                     "Para backups incrementais, mantenha ao menos o último snapshot já enviado.\n"
                     "Serão excluídos:");
}

void action_about(App *app)
{
    const char *authors[] = { "Mateus Calixto", NULL };
    gtk_show_about_dialog(GTK_WINDOW(app->window),
        "program-name", "Agbara Snapshots",
        "version", AGBARA_VERSION,
        "comments", "Crie, restaure e faça backup de snapshots Btrfs na Agbara Linux.\n\nDesenvolvedor: Mateus Calixto",
        "logo-icon-name", "drive-harddisk",
        "authors", authors,
        "copyright", "© 2026 Mateus Calixto",
        "license-type", GTK_LICENSE_GPL_3_0,
        NULL);
}
