CC ?= gcc
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share/n210-gemini
APPDIR ?= $(PREFIX)/share/applications

PKG_RAW_CFLAGS := $(shell pkg-config --cflags ncursesw libcurl)
PKG_CFLAGS := $(filter-out -D_XOPEN_SOURCE=%,$(PKG_RAW_CFLAGS))
PKG_LIBS := $(shell pkg-config --libs ncursesw libcurl)
X11_CFLAGS := $(shell pkg-config --cflags x11 2>/dev/null || true)
X11_LIBS := $(shell pkg-config --libs x11 2>/dev/null || echo -lX11)
HAVE_XFT := $(shell pkg-config --exists xft && echo 1 || echo 0)
ifeq ($(HAVE_XFT),1)
XFT_CFLAGS := -DHAVE_XFT $(shell pkg-config --cflags xft)
XFT_LIBS := $(shell pkg-config --libs xft)
else
XFT_CFLAGS :=
XFT_LIBS :=
endif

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
HOST_SRCS := src/host_x11.c
HOST_OBJS := $(HOST_SRCS:.c=.o)
TEST_SRCS := tests/unit_tests.c
TEST_OBJS := $(TEST_SRCS:.c=.o)

.PHONY: all strip test e2e test-google install uninstall clean

all: $(TARGET) $(HOST_TARGET)

$(TARGET): $(APP_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(HOST_TARGET): $(HOST_OBJS)
	$(CC) -std=c11 -Os -flto -pipe -Wall -Wextra -Werror $(ARCH_FLAGS) $(X11_CFLAGS) $(XFT_CFLAGS) -Isrc -o $@ $^ -flto $(X11_LIBS) $(XFT_LIBS)

src/host_x11.o: src/host_x11.c src/config.h
	$(CC) -std=c11 -Os -flto -pipe -Wall -Wextra -Werror $(ARCH_FLAGS) $(X11_CFLAGS) $(XFT_CFLAGS) -Isrc -c -o $@ $<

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
	install -m 0755 $(TARGET) "$(DESTDIR)$(BINDIR)/$(TARGET)"
	install -m 0755 $(HOST_TARGET) "$(DESTDIR)$(BINDIR)/$(HOST_TARGET)"
	install -m 0755 packaging/n210-gemini-google "$(DESTDIR)$(BINDIR)/n210-gemini-google"
	install -m 0755 packaging/n210-gemini-launch "$(DESTDIR)$(BINDIR)/n210-gemini-launch"
	install -m 0644 packaging/tmux.conf "$(DESTDIR)$(DATADIR)/tmux.conf"
	install -m 0644 packaging/icewm-winoptions.snippet "$(DESTDIR)$(DATADIR)/icewm-winoptions.snippet"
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
	rm -rf "$(DESTDIR)$(DATADIR)"

clean:
	rm -f $(APP_OBJS) $(HOST_OBJS) $(TEST_OBJS) $(TARGET) $(HOST_TARGET) $(TEST_BIN)
