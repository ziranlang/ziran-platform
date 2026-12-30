#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/ziran-platform.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM
"${CC:-cc}" -std=c99 -Wall -Wextra -Werror tests/host.c files.c posix/files.c streams.c -o "$work/host"
(cd "$work" && ./host)
