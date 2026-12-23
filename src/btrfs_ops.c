/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* btrfs_ops.c - GSubprocess + pkexec. Nada passa por shell. */
#include "btrfs_ops.h"

#include <gio/gio.h>
#include <string.h>
#include <unistd.h>

struct Job {
    gint          refs;
    GSubprocess  *proc;
    char        **argv;
    JobProgress   progress;
    JobDone       done;
    gpointer      data;
    GString      *out;
    char         *warnings;
    GError       *error;
};

typedef struct { Job *job; guint64 bytes; } Tick;

static void job_unref(Job *j)
{
    if (!g_atomic_int_dec_and_test(&j->refs)) return;
    g_clear_object(&j->proc);
    g_strfreev(j->argv);
    g_string_free(j->out, TRUE);
    g_free(j->warnings);
    g_clear_error(&j->error);
    g_free(j);
}

static gboolean deliver_tick(gpointer p)
{
    Tick *t = p;
    if (t->job->progress) t->job->progress(t->bytes, t->job->data);
    job_unref(t->job);
    g_free(t);
    return G_SOURCE_REMOVE;
}

static gboolean deliver_done(gpointer p)
{
    Job *j = p;
    j->done(j->out->str, j->warnings, j->error, j->data);
    job_unref(j);
    return G_SOURCE_REMOVE;
}

/* Traduz o código de saída (incluindo os do pkexec) em GError. */
static void set_exit_error(Job *j, const char *stderr_text)
{
    if (!g_subprocess_get_if_exited(j->proc)) {
        g_set_error_literal(&j->error, AGBARA_ERROR, EXIT_FAILED, "O helper foi interrompido");
        return;
    }
    int code = g_subprocess_get_exit_status(j->proc);
    if (code == 0) return;
    if (code == 126) {
        g_set_error_literal(&j->error, AGBARA_ERROR, code, "Autenticação cancelada");
        return;
    }
    if (code == 127) {
        /* O pkexec explica o motivo no stderr: mostre-o em vez de adivinhar. */
        g_autofree char *why = g_strdup(stderr_text ? stderr_text : "");
        g_strstrip(why);
        g_set_error(&j->error, AGBARA_ERROR, code,
                    "O pkexec não executou o helper.\n\n%s\n\n"
                    "Confira se há um agente polkit ativo na sessão.",
                    *why ? why : "(sem detalhes)");
        return;
    }
    const char *msg = stderr_text ? strstr(stderr_text, "ERRO: ") : NULL;
    g_autofree char *clean = g_strdup(msg ? msg + 6 : (stderr_text ? stderr_text : ""));
    g_strstrip(clean);
    g_set_error(&j->error, AGBARA_ERROR, code, "%s", *clean ? clean : "Falha no helper");
}

static gpointer worker(gpointer p)
{
    Job *j = p;
    g_autoptr(GDataInputStream) lines =
        g_data_input_stream_new(g_subprocess_get_stdout_pipe(j->proc));
    char *line;
    while ((line = g_data_input_stream_read_line(lines, NULL, NULL, NULL))) {
        if (g_str_has_prefix(line, "PROGRESS ")) {
            Tick *t = g_new(Tick, 1);
            t->job = j;
            t->bytes = g_ascii_strtoull(line + 9, NULL, 10);
            g_atomic_int_inc(&j->refs);
            g_idle_add(deliver_tick, t);
        } else {
            g_string_append(j->out, line);
            g_string_append_c(j->out, '\n');
        }
        g_free(line);
    }
    /* O helper escreve pouco no stderr, então lê-lo depois do stdout é seguro. */
    g_autoptr(GDataInputStream) errs =
        g_data_input_stream_new(g_subprocess_get_stderr_pipe(j->proc));
    g_autofree char *err = g_data_input_stream_read_upto(errs, "", 0, NULL, NULL, NULL);
    g_subprocess_wait(j->proc, NULL, NULL);
    set_exit_error(j, err);
    if (!j->error) j->warnings = g_strdup(err ? g_strstrip(err) : "");
    g_idle_add(deliver_done, j);
    return NULL;
}

Job *btrfs_ops_run(const char *const *args, JobProgress progress, JobDone done, gpointer data)
{
    const char *helper = g_getenv("AGBARA_SNAPSHOTS_HELPER");   /* desenvolvimento */
    g_autoptr(GPtrArray) argv = g_ptr_array_new();
    if (geteuid() != 0) g_ptr_array_add(argv, g_strdup("pkexec"));
    g_ptr_array_add(argv, g_strdup(helper ? helper : HELPER_PATH));
    for (; *args; args++) g_ptr_array_add(argv, g_strdup(*args));
    g_ptr_array_add(argv, NULL);

    Job *j = g_new0(Job, 1);
    j->refs = 1;
    j->argv = (char **)g_ptr_array_steal(argv, NULL);
    j->progress = progress;
    j->done = done;
    j->data = data;
    j->out = g_string_new(NULL);
    const char *program = helper ? helper : HELPER_PATH;
    if (!g_file_test(program, G_FILE_TEST_IS_EXECUTABLE)) {
        g_set_error(&j->error, AGBARA_ERROR, 127,
                    "Helper não instalado em %s.\nNa pasta do projeto, rode: sudo make install",
                    program);
        g_idle_add(deliver_done, j);
        return j;
    }
    j->proc = g_subprocess_newv((const char *const *)j->argv,
                                G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                G_SUBPROCESS_FLAGS_STDERR_PIPE, &j->error);
    if (!j->proc) {
        g_idle_add(deliver_done, j);
        return j;
    }
    g_thread_unref(g_thread_new("helper", worker, j));
    return j;
}

void btrfs_ops_cancel(Job *job)
{
    if (!job || !job->proc) return;
    GOutputStream *in = g_subprocess_get_stdin_pipe(job->proc);
    g_output_stream_write_all(in, "cancel\n", 7, NULL, NULL, NULL);
    g_output_stream_flush(in, NULL, NULL);
}
