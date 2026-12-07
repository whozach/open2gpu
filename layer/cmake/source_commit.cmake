# Open2GPU: write the source commit a build is made from into a header
# (O2G_SOURCE_COMMIT), for the layer and the probe (layer/src/source_commit.h).
# Run at every build; the header is rewritten only when the text changes, so
# an unchanged commit rebuilds nothing. SPDX-License-Identifier: MIT
#
#   cmake -DSRC=<source tree> -DOUT=<header> -P source_commit.cmake
# The commit is the full hash of HEAD, with "-dirty" when tracked files differ
# from it, or "unknown" without git (a copied tree, a sandbox without the
# repository).
execute_process(COMMAND git -C "${SRC}" rev-parse HEAD OUTPUT_VARIABLE c RESULT_VARIABLE r
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT r EQUAL 0 OR NOT c MATCHES "^[0-9a-f]+$")
  set(c "unknown")
else()
  execute_process(COMMAND git -C "${SRC}" status --porcelain --untracked-files=no OUTPUT_VARIABLE d RESULT_VARIABLE r2
                  ERROR_QUIET)
  if(NOT r2 EQUAL 0)
    set(c "${c}-unknown")
  elseif(NOT d STREQUAL "")
    set(c "${c}-dirty")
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
