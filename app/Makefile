PROG = Prometheus_Exporter
SRCS = main.c catalog.c registry.c events.c aoa.c collect.c vapix.c cJSON.c param_lines.c
OBJS = $(SRCS:.c=.o)
PKGS = axparameter axevent glib-2.0 gio-2.0 libcurl

# The manifest is the one place the version is written, so the binary reads it
# from there rather than carrying a copy that can drift.
APP_VERSION := $(shell sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([0-9][^"]*\)".*/\1/p' manifest.json | head -1)

CFLAGS += -Wall -Wextra -Werror -DAPP_VERSION=\"$(APP_VERSION)\" $(shell pkg-config --cflags $(PKGS))
CFLAGS += -ffunction-sections -fdata-sections
LDFLAGS += -Wl,-z,noexecstack -Wl,--gc-sections
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lm

all: $(PROG)

cJSON.o: cJSON.c
	$(CC) $(CFLAGS) -Wno-unused-function -c -o $@ $<

$(PROG): $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)
	$(STRIP) $@ 2>/dev/null || true

clean:
	rm -f $(PROG) $(OBJS)
