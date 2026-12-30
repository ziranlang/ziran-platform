# Ziran platform

This repository holds Ziran's host interfaces and platform providers. `files.c`
implements shared path and tree operations over `files.h`. On Linux,
`posix/files.c` supplies filesystem access, including the temporary files used
by `streams.c`.

## Local host tests

From this repository's root on Linux, run

```sh
sh tests/run.sh
```

The runner uses a POSIX shell, `mktemp`, and a C99 compiler (`cc` by default,
or set `CC` to a compiler executable). It builds only the host utilities above
and runs them in a temporary directory that it removes on exit. Use a local
`TMPDIR` that allows executable files and symbolic links.

The tests cover path boundaries, sorted directory entries, copying and pruning
real trees, symlink handling, empty and binary file mappings, and binary stream
round trips. They require no display, SDK, or network connection.
