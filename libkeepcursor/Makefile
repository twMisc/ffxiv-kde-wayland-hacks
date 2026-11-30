CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror -fPIC
LDFLAGS ?= -shared
PREFIX ?= $(HOME)/.local/share/keepcursor

.PHONY: all x86_64 i386 install clean

all: x86_64/libkeepcursor.so i686/libkeepcursor.so i386

x86_64: x86_64/libkeepcursor.so

x86_64/libkeepcursor.so: keepcursor.c
	mkdir -p x86_64
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ keepcursor.c

i686/libkeepcursor.so: keepcursor.c
	mkdir -p i686
	$(CC) -m32 $(CFLAGS) $(LDFLAGS) -o $@ keepcursor.c

i386:
	ln -sfn i686 i386

install: all
	install -Dm755 x86_64/libkeepcursor.so $(PREFIX)/x86_64/libkeepcursor.so
	install -Dm755 i686/libkeepcursor.so $(PREFIX)/i686/libkeepcursor.so
	ln -sfn i686 $(PREFIX)/i386

clean:
	rm -rf x86_64 i686 i386
