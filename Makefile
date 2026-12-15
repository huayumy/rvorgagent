CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra
PKG_CFLAGS := $(shell pkg-config --cflags libcurl openssl 2>/dev/null)
PKG_LIBS := $(shell pkg-config --libs libcurl openssl 2>/dev/null || echo "-lcurl -lcrypto")

SRC := main.c create.c term.c banner.c init.c tui.c api.c tools.c history.c jsonlite.c
HDR := rvorg.h jsonlite.h

.PHONY: all clean

all: rvorg

rvorg: $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(PKG_CFLAGS) -o $@ $(SRC) $(PKG_LIBS)

clean:
	rm -f rvorg
