CC         ?= cc
PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
CFLAGS     := -O2 -std=c11 -Wall -Wextra -Werror
ASAN_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1 -std=c11 -Wall -Wextra -Werror
VFLAGS     := -O2 -std=c11 -Wno-unused-function -Wno-unused-parameter
LDFLAGS    :=

SRCS       := src/main.c src/util.c src/docx.c src/pptx.c src/xlsx.c src/pdf.c src/create.c src/export.c src/preview.c src/md.c src/html.c src/txt.c src/history.c src/mcp.c
OBJS       := $(SRCS:.c=.o)
VOBJ       := vendor/miniz.o
BIN        := docpatch
ASAN_BIN   := docpatch-asan

.PHONY: all strip install uninstall asan test test-asan bench clean

all: $(BIN)

$(BIN): $(OBJS) $(VOBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(VOBJ) $(LDFLAGS)

src/%.o: src/%.c src/dh.h
	$(CC) $(CFLAGS) -c -o $@ $<

vendor/miniz.o: vendor/miniz.c vendor/miniz.h
	$(CC) $(VFLAGS) -c -o $@ $<

strip: $(BIN)
	strip $(BIN)

install: $(BIN)
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 755 $(BIN) "$(DESTDIR)$(BINDIR)/$(BIN)"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(BIN)"

asan: $(ASAN_BIN)

$(ASAN_BIN): $(SRCS) src/dh.h vendor/miniz.c vendor/miniz.h
	$(CC) $(ASAN_FLAGS) -Wno-unused-function -Wno-unused-parameter -o $@ $(SRCS) vendor/miniz.c

test: $(BIN)
	DOCPATCH_BIN=./$(BIN) bash tests/run_tests.sh
	DOCPATCH_BIN=./$(BIN) python3 tests/stress_docx.py
	DOCPATCH_BIN=./$(BIN) python3 tests/test_v2.py
	DOCPATCH_BIN=./$(BIN) python3 tests/test_v3.py

test-asan: $(ASAN_BIN)
	DOCPATCH_BIN=./$(ASAN_BIN) bash tests/run_tests.sh
	DOCPATCH_BIN=./$(ASAN_BIN) python3 tests/stress_docx.py
	DOCPATCH_BIN=./$(ASAN_BIN) python3 tests/test_v2.py
	DOCPATCH_BIN=./$(ASAN_BIN) python3 tests/test_v3.py

bench: $(BIN)
	python3 bench/run_bench.py

clean:
	rm -f $(OBJS) $(VOBJ) $(BIN) $(ASAN_BIN)
