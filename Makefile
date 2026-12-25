CC := gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -pedantic -pthread -Iinclude
SRC := src/mds.c src/lov_io.c src/main.c

all: build/pmtdsctl

build/pmtdsctl: $(SRC)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) -o $@

clean:
	rm -rf build

.PHONY: test sanitize
test: all
	./tests/smoke.sh

sanitize:
	@mkdir -p build
	$(CC) $(CFLAGS) -O1 -g -fsanitize=address,undefined $(SRC) -o build/pmtdsctl-asan
	BIN=./build/pmtdsctl-asan ./tests/smoke.sh
