# Makefile for clinews - CLI NEWS, a tiny terminal RSS/Atom reader.
#
# Copyright (C) 2026 Tálison de C. <https://github.com/talisondec>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, see <https://www.gnu.org/licenses/>.
#
# Works with both GNU make and BSD make.
# NOTE: recipe lines must start with a real TAB character.


CC      = cc
CFLAGS  = -ansi -pedantic -Wall -Wextra -O2
DEFS    = -D_POSIX_C_SOURCE=200112L
PREFIX  = /usr/local
BIN     = clinews

all: $(BIN)

$(BIN): clinews.c
	$(CC) $(CFLAGS) $(DEFS) -o $(BIN) clinews.c

install: $(BIN)
	mkdir -p $(DESTDIR)$(PREFIX)/bin
	cp $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	chmod 755 $(DESTDIR)$(PREFIX)/bin/$(BIN)

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)

clean:
	rm -f $(BIN)

.PHONY: all install uninstall clean
