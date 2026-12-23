/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* ui.h - janela principal (GTK3). */
#ifndef AGBARA_UI_H
#define AGBARA_UI_H

#include <gtk/gtk.h>
#include "btrfs_ops.h"

typedef enum { ONLY_ALL, ONLY_SYSTEM, ONLY_HOME } OnlyFilter;

typedef struct {
    GtkWidget *window, *infobar, *level, *usage_label;
    GtkWidget *view, *stack, *empty_new, *row_menu;
    GtkWidget *btn_new, *btn_refresh, *mi_retention, *mi_import;
    GtkWidget *btn_restore, *btn_delete, *btn_more;
    GtkWidget *mi_send, *mi_protect, *mi_details;
    GtkWidget *busy_box, *spinner, *status, *progress, *btn_cancel;
    GtkListStore *store;
    GtkTreeModel *filter, *sorted;
    Listing *listing;
    Job *job;               /* NULL quando ocioso */
    gboolean cancellable, show_subvolumes;
    OnlyFilter only;
} App;

/* ui.c */
void       ui_activate(GtkApplication *gapp, App *app);
void       ui_refresh(App *app);
GPtrArray *ui_selected(App *app);       /* SubvolInfo* sem posse */
void       ui_message(App *app, GtkMessageType type, const char *title, const char *detail);
/* Executa o helper mostrando o estado "ocupado"; `done` pode ser NULL. */
void       ui_run(App *app, const char *const *args, const char *what,
                  gboolean cancellable, JobDone done);

const char *ui_origin_name(const App *app, const char *origin);
char       *ui_format_date(gint64 when);

/* dialogs.c */
void action_create(App *app);
void action_delete(App *app);
void action_protect(App *app);
void action_restore(App *app);
void action_send(App *app);
void action_import(App *app);
void action_du(App *app);
void action_retention(App *app);
void action_about(App *app);
void action_details(App *app);

#endif
