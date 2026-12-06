# qproxy: NetQuake protocol proxy and entity state viewer.
#   make              Xlib only, no sound
#   make PIPEWIRE=1   also play the game's sounds through PipeWire
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation
LDLIBS = -lX11 -lm
SRC = main.c proto.c data.c view.c audio.c

ifeq ($(PIPEWIRE),1)
CFLAGS += -DHAVE_PIPEWIRE $(shell pkg-config --cflags libpipewire-0.3)
LDLIBS += $(shell pkg-config --libs libpipewire-0.3)
endif

qproxy: $(SRC) qp.h
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDLIBS)

clean:
	rm -f qproxy

.PHONY: clean
