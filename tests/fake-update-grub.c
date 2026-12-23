/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Mateus Calixto */
/* Substitui o update-grub no teste: registra os kernels vistos e a raiz do chroot. */
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    if (access("/etc/falhar-grub", F_OK) == 0) return 1;
    FILE *out = fopen("/boot/grub.cfg", "w"), *mi = fopen("/proc/self/mountinfo", "r");
    DIR *d = opendir("/boot");
    if (!out || !mi || !d) return 1;
    struct dirent *e;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, "vmlinuz-", 8)) fprintf(out, "%s\n", e->d_name);
    char line[1024], root[256], point[256];
    while (fgets(line, sizeof line, mi))
        if (sscanf(line, "%*s %*s %*s %255s %255s", root, point) == 2 && !strcmp(point, "/"))
            fprintf(out, "raiz=%s\n", root);
    return fclose(out) != 0;
}
