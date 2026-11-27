#!/usr/bin/env sh
#
# Host unit tests for the event catalog and the metric mapping; both need only
# glib.
#
#   sh tests/run.sh

set -eu

cd "$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"

CC=${CC:-cc}

# Homebrew often lacks pkg-config but has the .pc file, so fall back to its prefix.
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists glib-2.0; then
	GLIB_CFLAGS=$(pkg-config --cflags glib-2.0)
	GLIB_LIBS=$(pkg-config --libs glib-2.0)
elif command -v brew >/dev/null 2>&1 && [ -d "$(brew --prefix glib)" ]; then
	GLIB=$(brew --prefix glib)
	GLIB_CFLAGS="-I$GLIB/include/glib-2.0 -I$GLIB/lib/glib-2.0/include"
	GLIB_LIBS="-L$GLIB/lib -lglib-2.0"
else
	echo "glib development files not found; install pkg-config and glib" >&2
	exit 1
fi

OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

# cJSON is vendored as-is, so it is built without -Werror.
$CC -std=c11 -g -O1 -fsanitize=address,undefined -w -c -o "$OUT/cJSON.o" app/cJSON.c

# shellcheck disable=SC2086
$CC -std=c11 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -Iapp $GLIB_CFLAGS \
	-o "$OUT/test_exporter" \
	tests/test_exporter.c app/catalog.c app/registry.c app/aoa.c "$OUT/cJSON.o" \
	$GLIB_LIBS -lm

"$OUT/test_exporter" tests/fixtures
