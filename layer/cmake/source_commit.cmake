# Open2GPU: write the source commit a build is made from into a header
# (O2G_SOURCE_COMMIT), for the layer and the probe (layer/src/source_commit.h).
# Run at every build; the header is rewritten only when the text changes, so
# an unchanged commit rebuilds nothing. SPDX-License-Identifier: MIT
#
#   cmake -DSRC=<source tree> -DOUT=<header> -P source_commit.cmake
# In a git checkout (SRC/.git exists) the commit is the full hash of HEAD, with
# "-dirty" when tracked files differ from it. In a release tarball (no .git) it
# is the full hash in SRC/COMMIT, which scripts/release-check.sh writes. Else
# "unknown" (a copied tree, a sandbox without the repository). A tree without
# its own .git is never given the commit of a repository it happens to sit in.
set(c "unknown")
if(EXISTS "${SRC}/.git")
  execute_process(COMMAND git -C "${SRC}" rev-parse HEAD OUTPUT_VARIABLE c RESULT_VARIABLE r
                  OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(NOT r EQUAL 0 OR NOT c MATCHES "^[0-9a-f]+$")
    set(c "unknown")
  else()
    execute_process(COMMAND git -C "${SRC}" status --porcelain --untracked-files=no OUTPUT_VARIABLE d
                    RESULT_VARIABLE r2 ERROR_QUIET)
    if(NOT r2 EQUAL 0)
      set(c "${c}-unknown")
    elseif(NOT d STREQUAL "")
      set(c "${c}-dirty")
    endif()
  endif()
elseif(EXISTS "${SRC}/COMMIT")
  file(READ "${SRC}/COMMIT" f LIMIT 200)
  string(STRIP "${f}" f)
  string(LENGTH "${f}" n)
  if(f MATCHES "^[0-9a-f]+$" AND (n EQUAL 40 OR n EQUAL 64))
    set(c "${f}")
  endif()
endif()
set(text "// generated at build time by layer/cmake/source_commit.cmake\n#define O2G_SOURCE_COMMIT \"${c}\"\n")
set(old "")
if(EXISTS "${OUT}")
  file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL text)
  file(WRITE "${OUT}" "${text}")
endif()
