# PrettyGit - GNU Make 3.81 compatible.
#
# Overrides: CC, CFLAGS, CPPFLAGS, LDFLAGS, PREFIX, DESTDIR,
# NCURSES_CFLAGS, NCURSES_LIBS, BUILD_DIR.

BUILD_DIR ?= build
PREFIX ?= /usr/local
DESTDIR ?=

ifeq ($(origin CFLAGS),undefined)
CFLAGS = -std=c17 -O2 -g -Wall -Wextra
endif
ifeq ($(origin CPPFLAGS),undefined)
CPPFLAGS = -Isrc
endif
ifeq ($(origin LDFLAGS),undefined)
LDFLAGS =
endif

# Detect a wide ncurses at build time; fall back to -lncurses (macOS CLT).
ifeq ($(origin NCURSES_LIBS),undefined)
ifneq ($(shell command -v ncursesw-config 2>/dev/null),)
NCURSES_LIBS := $(shell ncursesw-config --libs)
NCURSES_CFLAGS := $(shell ncursesw-config --cflags)
else ifneq ($(shell command -v ncurses5-config 2>/dev/null),)
NCURSES_LIBS := $(shell ncurses5-config --libs)
NCURSES_CFLAGS := $(shell ncurses5-config --cflags)
else ifneq ($(shell command -v pkg-config 2>/dev/null),)
NCURSES_LIBS := $(shell pkg-config --libs ncursesw 2>/dev/null)
NCURSES_CFLAGS := $(shell pkg-config --cflags ncursesw 2>/dev/null)
endif
ifeq ($(NCURSES_LIBS),)
NCURSES_LIBS := -lncurses
endif
endif
ifeq ($(origin NCURSES_CFLAGS),undefined)
NCURSES_CFLAGS :=
endif
# The .c files define _XOPEN_SOURCE 700 themselves; drop the -D_XOPEN_SOURCE
# the ncurses config scripts emit (600) to avoid "redefined" warnings.
NCURSES_CFLAGS := $(filter-out -D_XOPEN_SOURCE%,$(NCURSES_CFLAGS))

ifeq ($(SANITIZE),1)
CFLAGS += -fsanitize=address,undefined -fno-sanitize-recover=all -O1 -g
LDFLAGS += -fsanitize=address,undefined
endif

ifeq ($(shell uname -s),Darwin)
WATCH_SRC := src/watch_fsevents.c
WATCH_LIBS := -framework CoreServices
else
ifeq ($(shell uname -s),Linux)
WATCH_SRC := src/watch_inotify.c
WATCH_LIBS :=
else
WATCH_SRC := src/watch_stub.c
WATCH_LIBS :=
endif
endif

CORE_SRCS := src/app.c src/app_log.c src/app_status.c \
             src/app_diff.c src/app_events.c src/log_view.c \
             src/status_view.c src/diff_render.c src/inspector_view.c \
             src/view_chrome.c src/draw.c src/scrollbar.c src/theme.c \
             src/diff_worker.c src/diff_layout.c src/diff_model.c src/diff_query.c \
             src/event_input.c src/git_argv.c src/git_error.c \
             src/git_process.c src/highlight.c \
             src/inspect_query.c src/log_graph.c src/log_model.c \
             src/log_query.c \
             src/status_model.c src/status_query.c src/text_util.c \
             src/watch.c $(WATCH_SRC)
SRCS := src/main.c $(CORE_SRCS)

OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS))
CORE_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(CORE_SRCS))
TEST_OBJS := $(CORE_OBJS) $(BUILD_DIR)/test_prettygit.o

.PHONY: all run test sanitize bench release install clean

all: prettygit

$(BUILD_DIR)/prettygit: $(OBJS)
	$(CC) $(LDFLAGS) -pthread $(OBJS) -o $@ $(NCURSES_LIBS) $(WATCH_LIBS)
	@if [ "$(RELEASE)" = "1" ]; then strip $@; fi

prettygit: $(BUILD_DIR)/prettygit
	rm -f $@
	cp -f $(BUILD_DIR)/prettygit $@

# -MMD -MP generate the real header dependencies next to each object.
$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -pthread $(NCURSES_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/test_prettygit.o: tests/test_prettygit.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/test_prettygit: $(TEST_OBJS) $(BUILD_DIR)/prettygit
	$(CC) $(LDFLAGS) -pthread $(TEST_OBJS) -o $@ $(NCURSES_LIBS) $(WATCH_LIBS)

run: all
	./prettygit $(ARGS)

test: prettygit $(BUILD_DIR)/test_prettygit
	./$(BUILD_DIR)/test_prettygit
	python3 tests/integration.py ./prettygit

# LeakSanitizer is unsupported on macOS; enable it only where it exists.
ifeq ($(shell uname -s),Linux)
SANITIZE_ASAN_OPTIONS = detect_leaks=1:halt_on_error=1
else
SANITIZE_ASAN_OPTIONS = halt_on_error=1
endif

sanitize:
	$(MAKE) BUILD_DIR=build-sanitize SANITIZE=1 build-sanitize/prettygit build-sanitize/test_prettygit
	./build-sanitize/test_prettygit
	ASAN_OPTIONS="$(SANITIZE_ASAN_OPTIONS)" UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 PG_QUICK=1 PRETTYGIT_BIN=./build-sanitize/prettygit python3 tests/integration.py ./build-sanitize/prettygit

bench: release
	python3 benchmarks/bench.py ./prettygit

release:
	$(MAKE) BUILD_DIR=build-release RELEASE=1 all

install: all
	mkdir -p "$(DESTDIR)$(PREFIX)/bin"
	rm -f "$(DESTDIR)$(PREFIX)/bin/prettygit"
	cp -f prettygit "$(DESTDIR)$(PREFIX)/bin/prettygit"
	chmod 0755 "$(DESTDIR)$(PREFIX)/bin/prettygit"

clean:
	rm -rf build build-release build-sanitize
	rm -f prettygit

# Auto-generated dependency files (-MMD -MP); missing ones are ignored.
-include $(OBJS:.o=.d) $(BUILD_DIR)/test_prettygit.d
