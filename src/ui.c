/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* ui.c - construção da janela, lista, painel de detalhes e estado ocupado. */
/* ui.c - janela principal: uma lista de snapshots e poucas ações. */
#include "ui.h"
#include <string.h>

enum { COL_PTR, COL_ICON, COL_TITLE, COL_WHAT, COL_DATE, COL_DATE_TEXT, COL_NOTE, N_COLS };

void ui_message(App *app, GtkMessageType type, const char *title, const char *detail)
{
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        type, GTK_BUTTONS_CLOSE, "%s", title);
    if (detail)
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

const char *ui_origin_name(const App *app, const char *origin)
{
    const FsInfo *fs = &app->listing->fs;
    if (!*origin) return "Outro";
    if (!strcmp(origin, fs->root_subvol)) return "Sistema";
    if (!strcmp(origin, fs->home_subvol)) return "Arquivos pessoais";
    return origin;
}

char *ui_format_date(gint64 when)
{
    g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(when);
    if (!d) return g_strdup("—");
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autoptr(GDateTime) yesterday = g_date_time_add_days(now, -1);
    g_autofree char *day = g_date_time_format(d, "%F");
    g_autofree char *today = g_date_time_format(now, "%F");
    g_autofree char *before = g_date_time_format(yesterday, "%F");
    if (!strcmp(day, today))  return g_date_time_format(d, "Hoje, %H:%M");
    if (!strcmp(day, before)) return g_date_time_format(d, "Ontem, %H:%M");
    return g_date_time_format(d, "%d/%m/%Y, %H:%M");
}

GPtrArray *ui_selected(App *app)
{
    GPtrArray *out = g_ptr_array_new();
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app->view));
    GtkTreeModel *model = NULL;
    GList *rows = gtk_tree_selection_get_selected_rows(sel, &model);
    for (GList *l = rows; l; l = l->next) {
        GtkTreeIter it;
        SubvolInfo *s = NULL;
        if (gtk_tree_model_get_iter(model, &it, l->data))
            gtk_tree_model_get(model, &it, COL_PTR, &s, -1);
        if (s) g_ptr_array_add(out, s);
    }
    g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
    return out;
}

/* ---------- o que está habilitado ---------- */

static void update_actions(App *app)
{
    g_autoptr(GPtrArray) sel = ui_selected(app);
    gboolean idle = app->job == NULL && app->listing != NULL;
    SubvolInfo *one = sel->len == 1 ? g_ptr_array_index(sel, 0) : NULL;
    const FsInfo *fs = app->listing ? &app->listing->fs : NULL;

    gboolean deletable = sel->len > 0;
    const char *why = NULL;
    for (guint i = 0; i < sel->len; i++) {
        SubvolInfo *s = g_ptr_array_index(sel, i);
        if (s->protected_) why = "Protegido: remova a proteção em \"Mais\"";
        else if (s->mounted || s->is_default || s->has_nested) why = "Em uso pelo sistema";
        if (why) deletable = FALSE;
    }
    gboolean restorable = one && fs && !fs->pending_reboot && one->snapshot &&
        *one->origin && strcmp(one->path, one->origin) &&
        (!strcmp(one->origin, fs->root_subvol) || !strcmp(one->origin, fs->home_subvol));

    gtk_widget_set_sensitive(app->btn_new, idle);
    gtk_widget_set_sensitive(app->empty_new, idle);
    gtk_widget_set_sensitive(app->btn_refresh, app->job == NULL);
    gtk_widget_set_sensitive(app->mi_retention, idle);
    gtk_widget_set_sensitive(app->mi_import, idle);
    gtk_widget_set_sensitive(app->btn_restore, idle && restorable);
    gtk_widget_set_sensitive(app->btn_delete, idle && deletable);
    gtk_widget_set_tooltip_text(app->btn_delete, why);
    gtk_widget_set_sensitive(app->btn_more, idle && sel->len > 0);

    gtk_widget_set_sensitive(app->mi_send, one && one->readonly);
    gtk_widget_set_sensitive(app->mi_protect, one != NULL);
    gtk_widget_set_sensitive(app->mi_details, one != NULL);
    gtk_menu_item_set_label(GTK_MENU_ITEM(app->mi_protect),
                            one && one->protected_ ? "Remover proteção" : "Proteger contra exclusão");
}

static void on_selection(GtkTreeSelection *sel, App *app)
{
    (void)sel;
    update_actions(app);
}

/* ---------- lista ---------- */

static gboolean row_visible(GtkTreeModel *model, GtkTreeIter *it, gpointer data)
{
    App *app = data;
    SubvolInfo *s = NULL;
    gtk_tree_model_get(model, it, COL_PTR, &s, -1);
    if (!s || !app->listing || !strcmp(s->path, SNAPDIR_NAME)) return FALSE;
    if (!s->snapshot && !app->show_subvolumes) return FALSE;

    const FsInfo *fs = &app->listing->fs;
    const char *origin = s->snapshot ? s->origin : s->path;
    if (app->only == ONLY_SYSTEM) return !strcmp(origin, fs->root_subvol);
    if (app->only == ONLY_HOME)   return !strcmp(origin, fs->home_subvol);
    return TRUE;
}

/* Lista vazia mostra um convite em vez de uma tabela em branco. */
static void update_empty(App *app)
{
    gboolean empty = app->listing && !gtk_tree_model_iter_n_children(app->filter, NULL);
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), empty ? "empty" : "list");
}

static void refilter(App *app)
{
    gtk_tree_selection_unselect_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(app->view)));
    gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(app->filter));
    update_empty(app);
}

static void on_only(GtkToggleButton *b, App *app)
{
    if (!gtk_toggle_button_get_active(b)) return;
    app->only = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "only"));
    refilter(app);
}

static void on_show_subvolumes(GtkCheckMenuItem *item, App *app)
{
    app->show_subvolumes = gtk_check_menu_item_get_active(item);
    refilter(app);
}

static char *row_title(const SubvolInfo *s)
{
    g_autofree char *name = g_path_get_basename(s->path);
    const char *main_text = *s->description ? s->description : *s->tag ? s->tag : name;
    if (main_text == name) return g_markup_printf_escaped("<b>%s</b>", name);
    return g_markup_printf_escaped("<b>%s</b>\n<small>%s</small>", main_text, name);
}

static void fill(App *app)
{
    gtk_list_store_clear(app->store);
    if (!app->listing) return;
    for (guint i = 0; i < app->listing->subvols->len; i++) {
        SubvolInfo *s = g_ptr_array_index(app->listing->subvols, i);
        g_autofree char *date = ui_format_date(s->created);
        g_autofree char *title = row_title(s);
        const char *note = s->mounted ? "Em uso"
            : !strcmp(s->kind, "pre-rollback") ? "Antes de restaurar"
            : !strcmp(s->kind, "imported") ? "Importado"
            : !strcmp(s->kind, "auto") ? "Automático"
            : s->snapshot && !s->readonly ? "Gravável" : "";
        gtk_list_store_insert_with_values(app->store, NULL, -1,
            COL_PTR, s, COL_ICON, s->protected_ ? "changes-prevent-symbolic" : NULL,
            COL_TITLE, title, COL_WHAT, ui_origin_name(app, s->snapshot ? s->origin : s->path),
            COL_DATE, s->created, COL_DATE_TEXT, date, COL_NOTE, note, -1);
    }

    const FsInfo *fs = &app->listing->fs;
    g_autofree char *f = g_format_size_full(fs->free_est, G_FORMAT_SIZE_IEC_UNITS);
    g_autofree char *t = g_format_size_full(fs->size, G_FORMAT_SIZE_IEC_UNITS);
    g_autofree char *text = g_strdup_printf("%s livres de %s", f, t);
    gtk_label_set_text(GTK_LABEL(app->usage_label), text);
    double frac = fs->size ? (double)fs->used / (double)fs->size : 0;
    gtk_level_bar_set_value(GTK_LEVEL_BAR(app->level), CLAMP(frac, 0, 1));

    gtk_widget_set_visible(app->infobar, fs->pending_reboot);
    update_empty(app);
}

/* ---------- execução do helper ---------- */

typedef struct { App *app; JobDone done; } Run;

static void set_busy(App *app, const char *what, gboolean cancellable)
{
    gboolean busy = what != NULL;
    gtk_label_set_text(GTK_LABEL(app->status), busy ? what : "");
    if (busy) gtk_spinner_start(GTK_SPINNER(app->spinner));
    else gtk_spinner_stop(GTK_SPINNER(app->spinner));
    app->cancellable = cancellable;
    gtk_widget_set_visible(app->busy_box, busy);
    gtk_widget_set_visible(app->progress, cancellable);
    gtk_widget_set_visible(app->btn_cancel, cancellable);
    gtk_widget_set_sensitive(app->btn_cancel, TRUE);
    gtk_widget_set_sensitive(app->view, !busy);
    update_actions(app);
}

static void run_progress(guint64 bytes, gpointer data)
{
    Run *r = data;
    g_autofree char *size = g_format_size_full(bytes, G_FORMAT_SIZE_IEC_UNITS);
    g_autofree char *t = g_strdup_printf("%s transferidos", size);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(r->app->progress), t);
    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(r->app->progress));  /* total é desconhecido */
}

static void run_done(const char *out, const char *warnings, const GError *error, gpointer data)
{
    Run *r = data;
    App *app = r->app;
    app->job = NULL;
    set_busy(app, NULL, FALSE);
    if (error)
        ui_message(app, GTK_MESSAGE_ERROR, "A operação falhou", error->message);
    else if (warnings && *warnings)
        ui_message(app, GTK_MESSAGE_WARNING, "Concluído com avisos", warnings);
    if (r->done) r->done(out, warnings, error, app);
    g_free(r);
}

void ui_run(App *app, const char *const *args, const char *what,
            gboolean cancellable, JobDone done)
{
    if (app->job) return;
    Run *r = g_new(Run, 1);
    r->app = app;
    r->done = done;
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(app->progress), 0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(app->progress), "Iniciando…");
    app->job = btrfs_ops_run(args, run_progress, run_done, r);
    set_busy(app, what, cancellable);
}

static void list_done(const char *out, const char *warnings, const GError *error, gpointer data)
{
    App *app = data;
    (void)warnings;
    if (error) return;
    g_autoptr(GError) perr = NULL;
    Listing *l = listing_parse(out, &perr);
    if (!l) {
        ui_message(app, GTK_MESSAGE_ERROR, "Não foi possível ler a lista", perr->message);
        return;
    }
    gtk_list_store_clear(app->store);
    listing_free(app->listing);
    app->listing = l;
    fill(app);
    update_actions(app);
}

void ui_refresh(App *app)
{
    const char *args[] = { "list", NULL };
    ui_run(app, args, "Lendo subvolumes…", FALSE, list_done);
}

/* ---------- construção ---------- */

static void on_cancel(GtkButton *b, App *app)
{
    gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
    btrfs_ops_cancel(app->job);
}

static gboolean on_delete_event(GtkWidget *w, GdkEvent *e, App *app)
{
    (void)w; (void)e;
    if (!app->job) return FALSE;
    ui_message(app, GTK_MESSAGE_INFO, "Há uma operação em andamento",
               app->cancellable ? "Aguarde ou cancele antes de fechar." : "Aguarde terminar.");
    return TRUE;
}

static void on_row_activated(GtkTreeView *v, GtkTreePath *p, GtkTreeViewColumn *c, App *app)
{
    (void)v; (void)p; (void)c;
    action_details(app);
}

/* Botão direito: seleciona a linha clicada e abre o mesmo menu do botão "Mais". */
static gboolean on_button_press(GtkWidget *view, GdkEventButton *e, App *app)
{
    if (e->button != GDK_BUTTON_SECONDARY || app->job) return FALSE;
    GtkTreePath *path = NULL;
    if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(view), (int)e->x, (int)e->y,
                                       &path, NULL, NULL, NULL))
        return FALSE;
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(view));
    if (!gtk_tree_selection_path_is_selected(sel, path)) {
        gtk_tree_selection_unselect_all(sel);
        gtk_tree_selection_select_path(sel, path);
    }
    gtk_tree_path_free(path);
    gtk_menu_popup_at_pointer(GTK_MENU(app->row_menu), (GdkEvent *)e);
    return TRUE;
}

#define SWAPPED(btn, fn) g_signal_connect_swapped(btn, "clicked", G_CALLBACK(fn), app)

static GtkWidget *menu_item(GtkWidget *menu, const char *label, GCallback fn, App *app)
{
    GtkWidget *i = gtk_menu_item_new_with_label(label);
    g_signal_connect_swapped(i, "activate", fn, app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
    return i;
}

static GtkWidget *build_toolbar(App *app)
{
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    app->btn_new = gtk_button_new_with_label("Criar snapshot");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->btn_new), "suggested-action");
    SWAPPED(app->btn_new, action_create);
    gtk_box_pack_start(GTK_BOX(bar), app->btn_new, FALSE, FALSE, 0);

    GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(tabs), "linked");
    const char *names[] = { "Todos", "Sistema", "Arquivos pessoais" };
    GtkWidget *first = NULL;
    for (int i = 0; i < 3; i++) {
        GtkWidget *r = gtk_radio_button_new_with_label_from_widget(
            first ? GTK_RADIO_BUTTON(first) : NULL, names[i]);
        if (!first) first = r;
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(r), FALSE);
        g_object_set_data(G_OBJECT(r), "only", GINT_TO_POINTER(i));
        g_signal_connect(r, "toggled", G_CALLBACK(on_only), app);
        gtk_container_add(GTK_CONTAINER(tabs), r);
    }
    gtk_box_set_center_widget(GTK_BOX(bar), tabs);

    GtkWidget *menu = gtk_menu_new();
    app->mi_import = menu_item(menu, "Importar backup…", G_CALLBACK(action_import), app);
    app->mi_retention = menu_item(menu, "Limpar snapshots antigos…",
                                  G_CALLBACK(action_retention), app);
    GtkWidget *show = gtk_check_menu_item_new_with_label("Mostrar subvolumes do sistema");
    g_signal_connect(show, "toggled", G_CALLBACK(on_show_subvolumes), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), show);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    menu_item(menu, "Sobre", G_CALLBACK(action_about), app);
    gtk_widget_show_all(menu);

    GtkWidget *more = gtk_menu_button_new();
    gtk_button_set_image(GTK_BUTTON(more),
        gtk_image_new_from_icon_name("view-more-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(more), menu);
    gtk_box_pack_end(GTK_BOX(bar), more, FALSE, FALSE, 0);

    app->btn_refresh = gtk_button_new_from_icon_name("view-refresh-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(app->btn_refresh, "Atualizar (F5)");
    SWAPPED(app->btn_refresh, ui_refresh);
    gtk_box_pack_end(GTK_BOX(bar), app->btn_refresh, FALSE, FALSE, 0);
    return bar;
}

static void add_column(App *app, const char *title, int col, int sort_col)
{
    GtkCellRenderer *r = gtk_cell_renderer_text_new();
    g_object_set(r, "ypad", 6, "xpad", 6, NULL);
    gboolean main_col = col == COL_TITLE;
    if (main_col) g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(
        title, r, main_col ? "markup" : "text", col, NULL);
    gtk_tree_view_column_set_expand(c, main_col);
    gtk_tree_view_column_set_sort_column_id(c, sort_col);
    gtk_tree_view_append_column(GTK_TREE_VIEW(app->view), c);
}

static GtkWidget *build_list(App *app)
{
    app->store = gtk_list_store_new(N_COLS, G_TYPE_POINTER, G_TYPE_STRING, G_TYPE_STRING,
                                    G_TYPE_STRING, G_TYPE_INT64, G_TYPE_STRING, G_TYPE_STRING);
    app->filter = gtk_tree_model_filter_new(GTK_TREE_MODEL(app->store), NULL);
    gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(app->filter),
                                           row_visible, app, NULL);
    app->sorted = gtk_tree_model_sort_new_with_model(app->filter);
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(app->sorted),
                                         COL_DATE, GTK_SORT_DESCENDING);
    app->view = gtk_tree_view_new_with_model(app->sorted);

    GtkCellRenderer *icon = gtk_cell_renderer_pixbuf_new();
    GtkTreeViewColumn *ic = gtk_tree_view_column_new_with_attributes("", icon,
                                                        "icon-name", COL_ICON, NULL);
    gtk_tree_view_column_set_min_width(ic, 28);
    gtk_tree_view_append_column(GTK_TREE_VIEW(app->view), ic);
    add_column(app, "Snapshot", COL_TITLE, COL_TITLE);
    add_column(app, "Conteúdo", COL_WHAT, COL_WHAT);
    add_column(app, "Criado em", COL_DATE_TEXT, COL_DATE);
    add_column(app, "", COL_NOTE, COL_NOTE);

    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app->view));
    gtk_tree_selection_set_mode(sel, GTK_SELECTION_MULTIPLE);
    g_signal_connect(sel, "changed", G_CALLBACK(on_selection), app);
    g_signal_connect(app->view, "row-activated", G_CALLBACK(on_row_activated), app);
    g_signal_connect(app->view, "button-press-event", G_CALLBACK(on_button_press), app);

    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw), GTK_SHADOW_IN);
    gtk_container_add(GTK_CONTAINER(sw), app->view);

    GtkWidget *empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_valign(empty, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(empty, GTK_ALIGN_CENTER);
    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<big><b>Nenhum snapshot aqui</b></big>");
    GtkWidget *hint = gtk_label_new("Um snapshot guarda o estado atual para você poder voltar depois.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    app->empty_new = gtk_button_new_with_label("Criar snapshot");
    gtk_widget_set_halign(app->empty_new, GTK_ALIGN_CENTER);
    SWAPPED(app->empty_new, action_create);
    gtk_container_add(GTK_CONTAINER(empty), title);
    gtk_container_add(GTK_CONTAINER(empty), hint);
    gtk_container_add(GTK_CONTAINER(empty), app->empty_new);

    app->stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(app->stack), sw, "list");
    gtk_stack_add_named(GTK_STACK(app->stack), empty, "empty");
    return app->stack;
}

/* Rodapé: espaço livre à esquerda, ações da seleção à direita. */
static GtkWidget *build_footer(App *app)
{
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *space = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_valign(space, GTK_ALIGN_CENTER);
    app->level = gtk_level_bar_new();
    /* Nesta barra, "cheio" é ruim: remove as cores padrão, que dizem o contrário. */
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(app->level), GTK_LEVEL_BAR_OFFSET_LOW);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(app->level), GTK_LEVEL_BAR_OFFSET_HIGH);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(app->level), GTK_LEVEL_BAR_OFFSET_FULL);
    gtk_widget_set_size_request(app->level, 180, -1);
    app->usage_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(app->usage_label), 0);
    gtk_container_add(GTK_CONTAINER(space), app->level);
    gtk_container_add(GTK_CONTAINER(space), app->usage_label);
    gtk_box_pack_start(GTK_BOX(bar), space, FALSE, FALSE, 0);

    app->row_menu = gtk_menu_new();
    app->mi_send = menu_item(app->row_menu, "Enviar backup para outro disco…",
                             G_CALLBACK(action_send), app);
    app->mi_protect = menu_item(app->row_menu, "Proteger contra exclusão",
                                G_CALLBACK(action_protect), app);
    menu_item(app->row_menu, "Calcular espaço usado", G_CALLBACK(action_du), app);
    app->mi_details = menu_item(app->row_menu, "Detalhes", G_CALLBACK(action_details), app);
    gtk_widget_show_all(app->row_menu);

    app->btn_restore = gtk_button_new_with_label("Restaurar…");
    app->btn_delete = gtk_button_new_with_label("Excluir…");
    app->btn_more = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(app->btn_more), "Mais");
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(app->btn_more), app->row_menu);
    gtk_menu_button_set_direction(GTK_MENU_BUTTON(app->btn_more), GTK_ARROW_UP);
    SWAPPED(app->btn_restore, action_restore);
    SWAPPED(app->btn_delete, action_delete);
    gtk_box_pack_end(GTK_BOX(bar), app->btn_restore, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), app->btn_more, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), app->btn_delete, FALSE, FALSE, 0);
    return bar;
}

void ui_activate(GtkApplication *gapp, App *app)
{
    /* Diálogos também usam a moldura do gerenciador de janelas. */
    g_object_set(gtk_settings_get_default(), "gtk-dialogs-use-header", FALSE, NULL);
    app->window = gtk_application_window_new(gapp);
    gtk_window_set_title(GTK_WINDOW(app->window), "Snapshots — Agbara Linux");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 760, 520);
    gtk_window_set_icon_name(GTK_WINDOW(app->window), "drive-harddisk");
    g_signal_connect(app->window, "delete-event", G_CALLBACK(on_delete_event), app);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app->window), root);

    app->infobar = gtk_info_bar_new();
    gtk_info_bar_set_message_type(GTK_INFO_BAR(app->infobar), GTK_MESSAGE_WARNING);
    GtkWidget *info = gtk_label_new("Restauração pronta: reinicie o computador para concluir.");
    gtk_label_set_line_wrap(GTK_LABEL(info), TRUE);
    gtk_container_add(GTK_CONTAINER(gtk_info_bar_get_content_area(GTK_INFO_BAR(app->infobar))), info);
    gtk_widget_show(info);
    gtk_widget_set_no_show_all(app->infobar, TRUE);
    gtk_box_pack_start(GTK_BOX(root), app->infobar, FALSE, FALSE, 0);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(body), 10);
    gtk_box_pack_start(GTK_BOX(root), body, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(body), build_toolbar(app), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(body), build_list(app), TRUE, TRUE, 0);

    /* Só aparece enquanto há uma operação. */
    app->busy_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->spinner = gtk_spinner_new();
    app->status = gtk_label_new("");
    app->progress = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(app->progress), TRUE);
    app->btn_cancel = gtk_button_new_with_label("Cancelar");
    g_signal_connect(app->btn_cancel, "clicked", G_CALLBACK(on_cancel), app);
    gtk_box_pack_start(GTK_BOX(app->busy_box), app->spinner, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->busy_box), app->status, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->busy_box), app->progress, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(app->busy_box), app->btn_cancel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(body), app->busy_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(body), build_footer(app), FALSE, FALSE, 0);

    GtkAccelGroup *accel = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(app->window), accel);
    gtk_widget_add_accelerator(app->btn_refresh, "clicked", accel, GDK_KEY_F5, 0, 0);
    gtk_widget_add_accelerator(app->btn_delete, "clicked", accel, GDK_KEY_Delete, 0, 0);

    gtk_widget_show_all(app->window);
    gtk_widget_hide(app->busy_box);
    update_actions(app);
    ui_refresh(app);
}
