# Contributing to Open2GPU

Thanks for helping. Open2GPU is early: the render core and its test program
run, no game runs on two GPUs yet. Start with
[docs/architecture.md](docs/architecture.md) for how the parts fit, then
[docs/testing.md](docs/testing.md) for what each test checks.

## Build

Needs CMake 3.20 or newer, a C++17 compiler (gcc or clang), the Vulkan headers
and loader, `glslc`, and Python 3. The app also needs PySide6.

```sh
cmake -S tools/afrtest -B build/afrtest -G Ninja   # builds the core, the link and afrtest
cmake --build build/afrtest
```

## Test

Everything below runs on the CPU only: no GPU and no Vulkan driver are used.
Tests that start afrtest run it with `--print-config` (it exits after parsing
its options) and with the Vulkan loader pointed at no driver.

```sh
ctest --test-dir build/afrtest                       # 25 tests (list: docs/testing.md)
tools/ci/cpu-matrix.sh                               # gcc, clang, gcc-asan, clang-asan, gcc-tsan, clang-tsan (core, afrtest, layer)
tools/ci/cpu-matrix.sh gcc-asan clang-tsan           # some variants only
tools/ci/include-check.sh g++ build/afrtest           # includes: each file alone, no standard header through another
(cd tools/app && python3 -m unittest test.test_app test.test_backend)
(cd tools/bench && python3 -m unittest discover -s tests -t .)
tools/ci/win-cross-check.sh <llvm-mingw>/bin [wine]  # Windows cross build of the core (docs/portability.md)
```

The matrix builds each variant into `build/matrix/<variant>`; the sanitizer
variants also run the pacing study and a 120-minute simulated soak. The
`cpu-tests` workflow runs the same script on every push and pull request, one
variant per job.

Longer runs by hand: `build/afrtest/core/o2g_soak --minutes 600`,
`build/afrtest/core/o2g_split_property_tests --seeds 3000`,
`python3 tools/afrtest/test_reader_fuzz.py --cases 1000 --seed 7`.

Runs on GPUs are not part of CI. They need two GPUs, the GPU guard and the run
plan in `tools/afrtest/GPU-PLAN.md`; please describe what you ran and attach
the numbers.

## Rules for changes

- **The pacing firewall.** Show times come from the display or a user setting,
  never from a time measured on a GPU. The split controller's per-GPU costs
  may only choose which GPU renders a frame. The firewall tests in `ctest`
  enforce this ([docs/architecture.md](docs/architecture.md#the-pacing-firewall));
  if your change trips them, change the design, not the test.
- **Frame log format.** Columns are only added at the end; readers go by
  column name ([docs/frame-feed.md](docs/frame-feed.md)). A new reader of a
  frame log goes into `tools/afrtest/test_reader_fuzz.py`.
- **New afrtest option.** Add it to afrtest's usage text, to the option list in
  `tools/afrtest/test_args_fuzz.py`, and to the user docs if users need it
  (`afrtest_docs` checks that the docs and the code agree).
- **Evidence.** "It compiles" is not a result. Add or extend a test that fails
  without your change, and say which tests you ran.
- **Anti-cheat.** Open2GPU does not hide from, spoof or bypass anti-cheat.
  Changes that do are not accepted (see the README's Warning section).
- **One warning text.** Risk statements about a feature live in one place,
  the README's Warning section. Link to it; do not add such text elsewhere.

## Commits and privacy

- Commit with your GitHub noreply address (GitHub Settings, Emails), not a
  personal one: `git config user.email "<id>+<user>@users.noreply.github.com"`.
- No personal data in files, commit messages or branch names: no home
  folders (write a placeholder such as `<home>`), names of people or machines,
  host names, monitor names, hardware serials, private IP addresses, tokens.
  Describe hardware by role ("the display GPU", "a PCIe Gen4 x4 slot").
- Before you push, run the scan; it must print `clean`:

  ```sh
  scripts/prepush-scan.sh --history
  ```

  It checks tracked and staged files and, with that option, every commit and
  diff on your branch and `origin/main`, for home paths, email addresses other
  than the noreply one, secrets, monitor names and serials, private IP
  addresses and benchmark scores. Extra private patterns can go in
  `.git/info/scan-blocklist` (one `LABEL<TAB>REGEX` per line; never pushed).

## Licence of contributions

Open2GPU's own code is under the MIT licence ([LICENSE](LICENSE)). By sending a change you agree that it
is under that licence. Every code file starts with `SPDX-License-Identifier: MIT`; a new file needs the
line too (`scripts/spdx-headers.py` checks, and `--fix` adds it).

Changes to the forks are different: a change to DXVK is under DXVK's zlib licence, and a change to
vkd3d-proton is under the LGPL 2.1 or later, like the files it changes. The same holds for their patches
in `patches/` ([patches/README.md](patches/README.md)). Do not copy third-party code into this repository;
if something must be vendored, it goes in its own folder with its licence text and a line in
[THIRD-PARTY.md](THIRD-PARTY.md).
