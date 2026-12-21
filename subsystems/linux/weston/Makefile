# SPDX-License-Identifier: GPL-2.0-or-later
# Build with Ubuntu's Weston 14.0.2 development headers outside the NT build.
OUT ?= .
MODULE = $(OUT)/ntseamless-shell.so
PACKAGES = libweston-14 wayland-server pixman-1
CPPFLAGS ?= $(shell pkg-config --cflags $(PACKAGES))
LDLIBS ?= $(shell pkg-config --libs $(PACKAGES))
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter
MODULEDIR ?= /usr/lib/$(shell $(CC) -print-multiarch)/weston

$(MODULE): ntseamless_shell.c ntsurface_abi.h
	$(CC) -std=gnu11 -pthread -fPIC -shared -Wl,-z,defs $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

.PHONY: install
install: $(MODULE)
	install -Dm644 $< $(DESTDIR)$(MODULEDIR)/ntseamless-shell.so
