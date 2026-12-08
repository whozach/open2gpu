#!/bin/sh
# Open2GPU: the gate of the mutation checks (ctest label `mutants`). They take minutes each, so the default
# ctest run (and CI) skips them: without O2G_MUTANTS=1 this prints why and exits 77 (ctest SKIP_RETURN_CODE);
# with it, it runs the command.
#   O2G_MUTANTS=1 ctest --test-dir build/afrtest -L mutants
# Run them before any change to a report, a title profile or a runner (docs/testing.md).
# SPDX-License-Identifier: MIT
if [ "${O2G_MUTANTS:-}" != 1 ]; then
  echo "skipped: a mutation check; it runs with O2G_MUTANTS=1 (O2G_MUTANTS=1 ctest -L mutants)"
  exit 77
fi
exec "$@"
