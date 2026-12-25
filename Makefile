CC := gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -pedantic -pthread -Iinclude
SRC := src/mds.c src/lov_io.c src/main.c

all: build/pmtdsctl

build/pmtdsctl: $(SRC)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) -o $@

clean:
	rm -rf build

.PHONY: test
test: all
	./tests/smoke.sh
