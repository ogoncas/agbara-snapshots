/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* main.c - ponto de entrada da interface (roda como usuário comum). */
#include "ui.h"

static void on_activate(GtkApplication *gapp, gpointer data)
{
    App *app = data;
    if (app->window) gtk_window_present(GTK_WINDOW(app->window));
    else ui_activate(gapp, app);
}

int main(int argc, char **argv)
{
    static App app;
    g_autoptr(GtkApplication) gapp =
        gtk_application_new("org.agbara.Snapshots", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(gapp, "activate", G_CALLBACK(on_activate), &app);
    int status = g_application_run(G_APPLICATION(gapp), argc, argv);
    listing_free(app.listing);
    return status;
}
