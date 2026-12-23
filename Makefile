# Agbara Snapshots - dependências (Debian Sid):
#   sudo apt install build-essential pkg-config libgtk-3-dev libbtrfsutil-dev btrfs-progs pkexec
CC      ?= cc
PREFIX  ?= /usr
DESTDIR ?=
SYSCONFDIR ?= /etc

CSTD     = -std=c17 -D_DEFAULT_SOURCE
WARN     = -Wall -Wextra -Wformat=2 -Wshadow -Wstrict-prototypes -Wmissing-prototypes
HARDEN   = -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE
CFLAGS  ?= -O2 -g
ALL_CFLAGS = $(CSTD) $(WARN) $(HARDEN) $(CFLAGS)
LDFLAGS_ALL = -pie -Wl,-z,relro,-z,now $(LDFLAGS)

HELPER_PATH = $(PREFIX)/libexec/agbara-snapshots-helper
GTK_CFLAGS  = $(shell pkg-config --cflags gtk+-3.0)
GTK_LIBS    = $(shell pkg-config --libs gtk+-3.0)
GLIB_CFLAGS = $(shell pkg-config --cflags glib-2.0)
GLIB_LIBS   = $(shell pkg-config --libs glib-2.0)

GUI_SRC    = src/main.c src/ui.c src/dialogs.c src/btrfs_ops.c src/common.c
HELPER_SRC = src/helper.c src/helper_ops.c src/helper_transfer.c src/helper_auto.c src/boot.c src/common.c
HEADERS    = $(wildcard src/*.h)

all: agbara-snapshots agbara-snapshots-helper

agbara-snapshots: $(GUI_SRC) $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(GTK_CFLAGS) -DHELPER_PATH='"$(HELPER_PATH)"' \
	    $(GUI_SRC) -o $@ $(LDFLAGS_ALL) $(GTK_LIBS)

# O helper (root) não carrega GTK: apenas GLib e libbtrfsutil.
agbara-snapshots-helper: $(HELPER_SRC) $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(GLIB_CFLAGS) $(HELPER_SRC) -o $@ $(LDFLAGS_ALL) $(GLIB_LIBS) -lbtrfsutil

tests/test_common: tests/test_common.c src/common.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(GLIB_CFLAGS) -Isrc tests/test_common.c src/common.c -o $@ $(GLIB_LIBS)

check: tests/test_common
	./tests/test_common

# Teste real em imagens Btrfs temporárias (precisa de root e de loop devices).
integration:
	sh tests/integration.sh
	sh tests/integration-boot.sh
	sh tests/integration-apt.sh
	sh tests/integration-grub.sh

install: all
	install -Dm755 agbara-snapshots $(DESTDIR)$(PREFIX)/bin/agbara-snapshots
	install -Dm755 agbara-snapshots-helper $(DESTDIR)$(HELPER_PATH)
	install -Dm755 data/grub/agbara-snapshots-grub $(DESTDIR)$(PREFIX)/libexec/agbara-snapshots-grub
	install -Dm755 data/grub/41_agbara-snapshots $(DESTDIR)$(SYSCONFDIR)/grub.d/41_agbara-snapshots
	install -Dm755 data/initramfs/hook \
	    $(DESTDIR)$(PREFIX)/share/initramfs-tools/hooks/agbara-snapshot
	install -Dm755 data/initramfs/local-bottom \
	    $(DESTDIR)$(PREFIX)/share/initramfs-tools/scripts/local-bottom/agbara-snapshot
	install -d $(DESTDIR)$(PREFIX)/share/polkit-1/actions
	sed 's|@HELPER_PATH@|$(HELPER_PATH)|' data/org.agbara.snapshots.policy.in \
	    > $(DESTDIR)$(PREFIX)/share/polkit-1/actions/org.agbara.snapshots.policy
	install -Dm644 data/org.agbara.Snapshots.desktop \
	    $(DESTDIR)$(PREFIX)/share/applications/org.agbara.Snapshots.desktop
	install -d $(DESTDIR)$(SYSCONFDIR)/apt/apt.conf.d
	sed 's|@HELPER_PATH@|$(HELPER_PATH)|g' data/80agbara-snapshots.in \
	    > $(DESTDIR)$(SYSCONFDIR)/apt/apt.conf.d/80agbara-snapshots
	test -e $(DESTDIR)$(SYSCONFDIR)/agbara-snapshots.conf || \
	    install -Dm644 data/agbara-snapshots.conf $(DESTDIR)$(SYSCONFDIR)/agbara-snapshots.conf

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/agbara-snapshots $(DESTDIR)$(HELPER_PATH) \
	    $(DESTDIR)$(PREFIX)/libexec/agbara-snapshots-grub \
	    $(DESTDIR)$(SYSCONFDIR)/grub.d/41_agbara-snapshots \
	    $(DESTDIR)$(PREFIX)/share/initramfs-tools/hooks/agbara-snapshot \
	    $(DESTDIR)$(PREFIX)/share/initramfs-tools/scripts/local-bottom/agbara-snapshot \
	    $(DESTDIR)$(SYSCONFDIR)/apt/apt.conf.d/80agbara-snapshots \
	    $(DESTDIR)$(PREFIX)/share/polkit-1/actions/org.agbara.snapshots.policy \
	    $(DESTDIR)$(PREFIX)/share/applications/org.agbara.Snapshots.desktop

clean:
	rm -f agbara-snapshots agbara-snapshots-helper tests/test_common

.PHONY: all check integration install uninstall clean
