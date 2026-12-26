CC = gcc
SQLITE_CFLAGS = $(shell pkg-config --cflags sqlite3 2>/dev/null)
SQLITE_LIBS = $(shell pkg-config --libs sqlite3 2>/dev/null)
ifeq ($(strip $(SQLITE_LIBS)),)
SQLITE_LIBS = -lsqlite3
endif
CFLAGS = -Wall -Wextra -O2 -I./src/daemon $(SQLITE_CFLAGS)
LDFLAGS = $(SQLITE_LIBS)
GTK_CFLAGS = $(shell pkg-config --cflags gtk4 2>/dev/null)
GTK_LIBS = $(shell pkg-config --libs gtk4 2>/dev/null)

all: clippyd clippyctl

gui: clippy-gui

clippyd: src/daemon/main.c src/daemon/database.c src/daemon/socket.c
	$(CC) $(CFLAGS) -o $@ src/daemon/main.c src/daemon/database.c src/daemon/socket.c $(LDFLAGS)

clippyctl: src/cli/main.c
	$(CC) -Wall -Wextra -O2 -o $@ src/cli/main.c

clippy-gui: src/gui/main.c
	@if [ -z "$(GTK_LIBS)" ]; then echo "gtk4 not found (pkg-config gtk4). Install GTK4 dev packages."; exit 1; fi
	$(CC) -Wall -Wextra -O2 $(GTK_CFLAGS) -o $@ src/gui/main.c $(GTK_LIBS)

clean:
	rm -f clippyd clippyctl clippy-gui

.PHONY: all gui clean
