CC       ?= cc
CFLAGS   ?= -std=c11 -Wall -Wextra -Wpedantic -O2 -g
CPPFLAGS += -D_GNU_SOURCE
PREFIX   ?= /usr/local

SRC := $(wildcard src/*.c)
OBJ := $(SRC:src/%.c=build/%.o) build/viewer.o
BIN := proctape

.PHONY: all clean test test-viewer asan install uninstall

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

build/%.o: src/%.c $(wildcard src/*.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

build/viewer.o: src/viewer.S web/viewer.html | build
	$(CC) -c -o $@ $<

build:
	mkdir -p build

test: $(BIN)
	python3 tests/test_recorder.py ./$(BIN)

# Needs Node.js and Playwright, see .github/workflows/ci.yml.
test-viewer: $(BIN)
	node tests/test_viewer.js ./$(BIN)

# Build with AddressSanitizer + UBSan and run the tests against it.
asan: clean
	$(MAKE) CFLAGS="-std=c11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover -fno-omit-frame-pointer"
	python3 tests/test_recorder.py ./$(BIN)

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	install -Dm644 docs/proctape.1 $(DESTDIR)$(PREFIX)/share/man/man1/proctape.1

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN) $(DESTDIR)$(PREFIX)/share/man/man1/proctape.1

clean:
	rm -rf build $(BIN)
