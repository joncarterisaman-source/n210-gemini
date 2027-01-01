CC ?= gcc
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share/n210-gemini
APPDIR ?= $(PREFIX)/share/applications
ICONDIR_PNG ?= $(PREFIX)/share/icons/hicolor/64x64/apps
ICONDIR_SVG ?= $(PREFIX)/share/icons/hicolor/scalable/apps
PIXMAPDIR ?= $(PREFIX)/share/pixmaps

PKG_RAW_CFLAGS := $(shell pkg-config --cflags ncursesw libcurl)
PKG_CFLAGS := $(filter-out -D_XOPEN_SOURCE=%,$(PKG_RAW_CFLAGS))
PKG_LIBS := $(shell pkg-config --libs ncursesw libcurl)
X11_CFLAGS := $(shell pkg-config --cflags gtk+-3.0 webkit2gtk-4.1 vte-2.91)
X11_LIBS := $(shell pkg-config --libs gtk+-3.0 webkit2gtk-4.1 vte-2.91)

ARCH_FLAGS :=
ifeq ($(BONNELL),1)
ARCH_FLAGS := -march=bonnell -mtune=bonnell
endif

CFLAGS := -std=c11 -Os -flto -pipe -Wall -Wextra -Werror -D_XOPEN_SOURCE=700 $(ARCH_FLAGS) $(PKG_CFLAGS) -Isrc
LDFLAGS := -flto $(PKG_LIBS)

TARGET := n210-gemini
HOST_TARGET := n210-gemini-host
TEST_BIN := unit_tests

CORE_SRCS := src/config.c src/json.c src/gemini_api.c src/chat_store.c src/bridge.c
CORE_OBJS := $(CORE_SRCS:.c=.o)
APP_SRCS := $(CORE_SRCS) src/ui.c src/main.c
APP_OBJS := $(APP_SRCS:.c=.o)
HOST_SRCS := src/host_app.c
HOST_OBJS := $(HOST_SRCS:.c=.o)
TEST_SRCS := tests/unit_tests.c
TEST_OBJS := $(TEST_SRCS:.c=.o)

.PHONY: all strip test e2e test-google install uninstall clean

all: $(TARGET) $(HOST_TARGET)

$(TARGET): $(APP_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(HOST_TARGET): $(HOST_OBJS)
	$(CC) -std=c11 -O2 -flto -pipe -Wall -Wextra -Werror $(ARCH_FLAGS) $(X11_CFLAGS) -Isrc -o $@ $^ -flto $(X11_LIBS)

src/host_app.o: src/host_app.c src/config.h
	$(CC) -std=c11 -O2 -flto -pipe -Wall -Wextra -Werror $(ARCH_FLAGS) $(X11_CFLAGS) -Isrc -c -o $@ $<

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

tests/%.o: tests/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

strip: $(TARGET) $(HOST_TARGET)
	strip --strip-unneeded $(TARGET) $(HOST_TARGET)

$(TEST_BIN): $(CORE_OBJS) $(TEST_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

test: $(TEST_BIN)
	./$(TEST_BIN)

e2e: $(TARGET)
	python3 tests/e2e_tmux_test.py

test-google: $(TARGET) $(HOST_TARGET)
	sh tests/e2e_google_mode_test.sh

install: $(TARGET) $(HOST_TARGET)
	install -d "$(DESTDIR)$(BINDIR)"
	install -d "$(DESTDIR)$(DATADIR)"
	install -d "$(DESTDIR)$(APPDIR)"
	install -d "$(DESTDIR)$(ICONDIR_PNG)"
	install -d "$(DESTDIR)$(ICONDIR_SVG)"
	install -d "$(DESTDIR)$(PIXMAPDIR)"
	install -m 0755 $(TARGET) "$(DESTDIR)$(BINDIR)/$(TARGET)"
	install -m 0755 $(HOST_TARGET) "$(DESTDIR)$(BINDIR)/$(HOST_TARGET)"
	install -m 0755 packaging/n210-gemini-google "$(DESTDIR)$(BINDIR)/n210-gemini-google"
	install -m 0755 packaging/n210-gemini-launch "$(DESTDIR)$(BINDIR)/n210-gemini-launch"
	install -m 0644 packaging/tmux.conf "$(DESTDIR)$(DATADIR)/tmux.conf"
	install -m 0644 packaging/icewm-winoptions.snippet "$(DESTDIR)$(DATADIR)/icewm-winoptions.snippet"
	install -m 0644 packaging/n210-gemini.png "$(DESTDIR)$(DATADIR)/n210-gemini.png"
	install -m 0644 packaging/n210-gemini.png "$(DESTDIR)$(ICONDIR_PNG)/n210-gemini.png"
	install -m 0644 packaging/n210-gemini.svg "$(DESTDIR)$(ICONDIR_SVG)/n210-gemini.svg"
	install -m 0644 packaging/n210-gemini.png "$(DESTDIR)$(PIXMAPDIR)/n210-gemini.png"
	N210_BIN="$(BINDIR)/n210-gemini-launch" awk ' \
		BEGIN { \
			b = ENVIRON["N210_BIN"]; \
			if (b ~ /[ \t"'\''\\$$&|;<>()]/) { \
				gsub(/\\/, "\\\\", b); \
				gsub(/"/, "\\\"", b); \
				b = "\"" b "\""; \
			} \
		} \
		/^Exec=/ { print "Exec=" b; next } \
		{ print }' packaging/n210-gemini.desktop > "$(DESTDIR)$(APPDIR)/n210-gemini.desktop"
	chmod 0644 "$(DESTDIR)$(APPDIR)/n210-gemini.desktop"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(TARGET)"
	rm -f "$(DESTDIR)$(BINDIR)/$(HOST_TARGET)"
	rm -f "$(DESTDIR)$(BINDIR)/n210-gemini-google"
	rm -f "$(DESTDIR)$(BINDIR)/n210-gemini-launch"
	rm -f "$(DESTDIR)$(APPDIR)/n210-gemini.desktop"
	rm -f "$(DESTDIR)$(ICONDIR_PNG)/n210-gemini.png"
	rm -f "$(DESTDIR)$(ICONDIR_SVG)/n210-gemini.svg"
	rm -f "$(DESTDIR)$(PIXMAPDIR)/n210-gemini.png"
	rm -rf "$(DESTDIR)$(DATADIR)"

clean:
	rm -f $(APP_OBJS) $(HOST_OBJS) $(TEST_OBJS) $(TARGET) $(HOST_TARGET) $(TEST_BIN)
