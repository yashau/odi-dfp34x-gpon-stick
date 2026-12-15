# odi: the stick's management CLI.
#
#   make                 host build of odi (CC, CFLAGS, LDFLAGS honoured)
#   make test            host tests, under ASan and UBSan
#   make CC=mips-linux-muslsf-gcc CFLAGS='-Os -march=mips1 ...' LDFLAGS=-static
#                        the stick's binary (the cross flags come from fw/build)
#
# Test builds always use the host compiler (HOSTCC).

CC ?= cc
HOSTCC ?= cc
CFLAGS ?= -Os
LDFLAGS ?=
WARN = -std=c99 -D_GNU_SOURCE -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes \
       -Wmissing-prototypes -Wformat=2 -Wno-format-nonliteral
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g -O1

LIB = src/toml.c src/reg.c src/cfg.c src/rtdrv.c src/omci.c src/ubootenv.c src/ctl.c \
      src/confirm.c src/apply.c src/util.c src/show.c src/import.c src/flash.c \
      src/md5.c src/fw.c src/boot.c src/daemon.c src/guard.c src/clock.c src/log.c \
      src/logd.c src/dns.c src/sntp.c
HDR = $(wildcard src/*.h)

all: odi

odi: $(LIB) src/main.c src/hw_linux.c $(HDR)
	$(CC) $(CFLAGS) $(WARN) $(LDFLAGS) -o $@ $(LIB) src/main.c src/hw_linux.c -lm

# odi with the fake backend, for the CLI tests.
odi-host: $(LIB) src/main.c src/hw_linux.c tests/fake_hw.c $(HDR) tests/fake_hw.h
	$(HOSTCC) $(SAN) $(WARN) -DODI_FAKE_HW -o $@ $(LIB) src/main.c src/hw_linux.c tests/fake_hw.c -lm

UNIT = tests/unit.c tests/unit_net.c tests/fake_hw.c

unit: $(LIB) $(UNIT) $(HDR) tests/fake_hw.h tests/check.h
	$(HOSTCC) $(SAN) $(WARN) -Wno-missing-prototypes -DODI_FAKE_HW -o $@ $(LIB) $(UNIT) -lm

test: unit odi-host odi
	./unit
	sh tests/cli.sh ./odi-host
	sh tests/boot.sh ./odi-host
	sh tests/guard.sh ./odi-host
	sh tests/lognet.sh ./odi-host
	sh tests/coverage.sh ./odi-host

clean:
	rm -f odi odi-host unit

.PHONY: all test clean
