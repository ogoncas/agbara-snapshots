/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* btrfs_ops.h - lado sem privilégios: executa o helper de forma assíncrona. */
#ifndef AGBARA_BTRFS_OPS_H
#define AGBARA_BTRFS_OPS_H

#include "common.h"

typedef struct Job Job;

/* Chamados sempre na thread principal (GTK). */
typedef void (*JobProgress)(guint64 bytes, gpointer data);
typedef void (*JobDone)(const char *output, const char *warnings,
                        const GError *error, gpointer data);

/* `args`: vetor terminado em NULL, começando pelo subcomando. */
Job  *btrfs_ops_run(const char *const *args, JobProgress progress,
                    JobDone done, gpointer data);
void  btrfs_ops_cancel(Job *job);     /* só tem efeito em send/import */

#endif
