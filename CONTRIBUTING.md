# Contributing to Open2GPU

Thanks for helping. Open2GPU is early: the render core and its test program
run, no game runs on two GPUs yet. Start with
[docs/architecture.md](docs/architecture.md) for how the parts fit, then
[docs/testing.md](docs/testing.md) for what each test checks.

The DXVK and vkd3d-proton forks are not published yet, and `patches/` is empty for now. What you can
build today: the render core, the link, afrtest, the desktop app, the Vulkan layer and the Direct3D 11
test program; their CPU tests ("Test" below) need no GPU. The two-GPU parts need two usable GPUs and are
parked; the Direct3D 11 test program runs on two GPUs only with the unpublished DXVK fork.

## Build

Needs CMake 3.20 or newer, a C++17 compiler (gcc or clang), the Vulkan headers
and loader, `glslc`, and Python 3.11 or newer (the app and the bench). The app also needs PySide6. Ninja is optional: without it, leave
out `-G Ninja`.

```sh
cmake -S tools/afrtest -B build/afrtest -G Ninja   # builds the core, the link and afrtest
cmake --build build/afrtest
```

## Test

Everything below runs on the CPU only: no GPU and no Vulkan driver are used.
Tests that start afrtest run it with `--print-config` (it exits after parsing
its options) and with the Vulkan loader pointed at no driver.

```sh
ctest --test-dir build/afrtest                       # the list and what each checks: docs/testing.md
tools/ci/cpu-matrix.sh                               # gcc, clang, gcc-asan, clang-asan, gcc-tsan, clang-tsan (core, afrtest, layer)
tools/ci/cpu-matrix.sh gcc-asan clang-tsan           # some variants only
tools/ci/include-check.sh g++ build/afrtest           # includes: each file alone, no standard header through another
(cd tools/app && python3 -m unittest test.test_app test.test_backend)
(cd tools/bench && python3 -m unittest discover -s tests -t .)
tools/ci/win-cross-check.sh <llvm-mingw>/bin [wine]  # Windows cross build of the core (docs/portability.md)
tools/ci/win-layer-check.sh <llvm-mingw>/bin         # Windows link check of the Vulkan layer DLL
```

The matrix builds each variant into `build/matrix/<variant>`; the sanitizer
variants also run the pacing study and a 120-minute simulated soak. The
`cpu-tests` workflow runs the same script on every push and pull request, one
variant per job.

Longer runs by hand: `build/afrtest/core/o2g_soak --minutes 600`,
`build/afrtest/core/o2g_split_property_tests --seeds 3000`,
`python3 tools/afrtest/test_reader_fuzz.py --cases 1000 --seed 7`.

Runs on GPUs are not part of CI. They need two GPUs, a GPU guard if you have one (none ships with
Open2GPU) and the run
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

## Reporting problems and asking for features

Use the repository's **Issues** tab: the **Bug report** form for a problem, the **Feature request** form
for an idea or a question. Before you file, read "Reporting a problem" and "What we do not support" in the [README](README.md). A report is
easiest to act on with a diagnostics zip (Help, Save diagnostics), the exact steps, and whether it also
happens with Open2GPU off. For a feature, say which game or situation it is for and what you measured.
Reports and pull requests about getting around anti-cheat, cracked games or system hacks are closed
without discussion.

## Pull requests

- Keep a pull request to one change. Say what you ran (the tests in "Test" above), and attach GPU
  numbers only if you ran on two GPUs, under a GPU guard if you have one (see "Test").
- By sending it you confirm that you wrote it or have the right to send it under the terms of the files
  it changes (see "Terms for contributions"). No sign-off line and no separate agreement are needed.
- Changes to DXVK or vkd3d-proton themselves go to those projects by their own rules, sent by a person.
  Do not open issues or pull requests there on Open2GPU's behalf from scripts or bots.
- Use your GitHub noreply address (see "Commits and privacy").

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

## Terms for contributions

Open2GPU's own code is MIT, and a change you send is under the same terms. Changes to the forks follow
their upstream projects' terms (DXVK: zlib; vkd3d-proton: LGPL 2.1 or later), and so do their patches in
`patches/`. Every code file starts with the SPDX line; `scripts/spdx-headers.py` checks it and can
add it (see its help). Do not copy third-party code into this repository. The details: [NOTICE](NOTICE),
[THIRD-PARTY.md](THIRD-PARTY.md) and [patches/README.md](patches/README.md).
