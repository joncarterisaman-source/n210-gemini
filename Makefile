CC ?= gcc
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share/n210-gemini
APPDIR ?= $(PREFIX)/share/applications

PKG_RAW_CFLAGS := $(shell pkg-config --cflags ncursesw libcurl)
PKG_CFLAGS := $(filter-out -D_XOPEN_SOURCE=%,$(PKG_RAW_CFLAGS))
PKG_LIBS := $(shell pkg-config --libs ncursesw libcurl)

ARCH_FLAGS :=
ifeq ($(BONNELL),1)
ARCH_FLAGS := -march=bonnell -mtune=bonnell
endif

CFLAGS := -std=c11 -Os -flto -pipe -Wall -Wextra -Werror -D_XOPEN_SOURCE=700 $(ARCH_FLAGS) $(PKG_CFLAGS) -Isrc
LDFLAGS := -flto $(PKG_LIBS)

TARGET := n210-gemini
TEST_BIN := unit_tests

CORE_SRCS := src/config.c src/json.c src/gemini_api.c src/chat_store.c src/bridge.c
CORE_OBJS := $(CORE_SRCS:.c=.o)
APP_SRCS := $(CORE_SRCS) src/ui.c src/main.c
APP_OBJS := $(APP_SRCS:.c=.o)
TEST_SRCS := tests/unit_tests.c
TEST_OBJS := $(TEST_SRCS:.c=.o)

.PHONY: all strip test e2e test-google install uninstall clean

all: $(TARGET)

$(TARGET): $(APP_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

tests/%.o: tests/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

strip: $(TARGET)
	strip --strip-unneeded $(TARGET)

$(TEST_BIN): $(CORE_OBJS) $(TEST_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

test: $(TEST_BIN)
	./$(TEST_BIN)

e2e: $(TARGET)
	python3 tests/e2e_tmux_test.py

test-google: $(TARGET)
	sh tests/e2e_google_mode_test.sh

install: $(TARGET)
	install -d "$(DESTDIR)$(BINDIR)"
	install -d "$(DESTDIR)$(DATADIR)"
	install -d "$(DESTDIR)$(APPDIR)"
	install -m 0755 $(TARGET) "$(DESTDIR)$(BINDIR)/$(TARGET)"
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
	rm -f "$(DESTDIR)$(BINDIR)/n210-gemini-google"
	rm -f "$(DESTDIR)$(BINDIR)/n210-gemini-launch"
	rm -f "$(DESTDIR)$(APPDIR)/n210-gemini.desktop"
	rm -rf "$(DESTDIR)$(DATADIR)"

clean:
	rm -f $(APP_OBJS) $(TEST_OBJS) $(TARGET) $(TEST_BIN)
