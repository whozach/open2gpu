# Your first 30 minutes as a tester

You have **one NVIDIA graphics card and Linux**. Open2GPU needs **two cards** to do its job, so on your PC
it cannot make anything faster, and nothing here claims it can. What you can do is check that the code
builds and its tests pass, that the app sees your PC correctly, and measure one card's baseline with our
test scene. That is useful: it catches build problems, wrong messages and driver differences.

**Read first (2 minutes):** the [README warning](../README.md#warning). Open2GPU is early and
experimental. Do **not** use it with any game that has anti-cheat, do not copy its files into a game, and
do not copy anything into a system folder. Everything below only reads, builds in the project folder, or
runs our own test program. Nothing changes your driver, kernel or settings, and nothing needs root.

## 1. Look at your PC (3 minutes, read-only)

```sh
lspci -D | grep -i -E 'vga|3d'                                   # your card and its PCI address
nvidia-smi --query-gpu=name,driver_version --format=csv         # card model and driver version
vulkaninfo --summary                                            # the Vulkan version and the card
```

Write down the card model, the driver version and the Vulkan version. The issue form asks for them.

## 2. Build and run the tests (10-25 minutes, CPU only)

```sh
cmake -S tools/afrtest -B build/afrtest -G Ninja        # needs CMake, a C++17 compiler, the Vulkan headers, glslc, Python 3.11+
cmake --build build/afrtest
ctest --test-dir build/afrtest -j4 --timeout 900       # no GPU is used
```

Ninja is optional: without it, leave out `-G Ninja`. Every test should pass except the mutation checks
(label `mutants`), which show as skipped: they take minutes each and run only with
`O2G_MUTANTS=1 ctest --test-dir build/afrtest -L mutants`. If a test fails, that is a good report: keep
the last 30 lines of the output.

## 3. Let the app look at your PC (5 minutes, no game)

The app needs Python 3.11 or newer and PySide6. It reads your system files; it starts no game and changes
nothing.

```sh
tools/app/open2gpu doctor            # health check, one line per item with "what to do"
tools/app/open2gpu --page guide      # the Setup guide window
```

**What you should see on one card:** the GPU line is a warning ("Only one card here? Choose Settings →
GPUs: One GPU ..."), and the render build line says it is not available yet. That is expected. Open
Settings → GPUs and choose **One GPU (GPU0 only)**: the Setup guide step then reads "One GPU (GPU0)", and
the app looks at GPU0 alone. The modified DXVK the app launches games with is **not published yet**, so
a profile with Open2GPU on cannot start for you, and in One-GPU mode it is refused ("Turn Open2GPU off
for this game to run it on GPU0"). Please do not try to work around that.

Wrong or confusing wording is worth reporting: say which message, and what you expected it to say.

## 4. One-card baseline with our test scene (5 minutes, optional, one short GPU run)

This runs one card at full load for a few seconds and shows nothing on your screen. Do it only when no
game, video encode or other heavy GPU job is running, the card has good cooling, and you are at the PC.
Stop with Ctrl+C if the desktop freezes or the fans run away.

```sh
build/afrtest/afrtest --list                                              # confirms the card (asks the driver, changes nothing)
build/afrtest/afrtest --gpu gpu0 --target-ms 12 --frames 600 --ramp-s 2 --out runs/one-card
cat runs/one-card/summary.json                                            # average fps, 1% low, frame times
journalctl -k -b | grep -i -E 'xid|nvrm|aer'                              # kernel messages: should be empty or boring
```

The scene is calibrated to about 12 ms of GPU time per frame, so expect roughly 80 fps. Your number is
only useful for comparing your card with itself; do not compare it with the numbers in the README
(different card, different slot, different load). If `journalctl` shows a line with `Xid` or `NVRM`,
**stop, do not repeat the run**, and report it. (`journalctl -k` may need your user in the
`systemd-journal` group.)

Optional: `tools/bench/o2g-bench gpus` lists the card, free memory and PCIe link, and
`tools/bench/o2g-bench selftest --no-guard` checks the bench tool with a synthetic load. The selftest puts
no load on the GPU: its one real GPU run is made only with `--afrtest PATH --gpu N`, and on a PC with one
card only `--gpu 0` is accepted. `--no-guard` is needed because you have no GPU guard script; a guard is
optional (see the [glossary](glossary.md)).

## 5. What not to run

- **Games with anti-cheat** (the app also refuses those it recognises by file names, but it can miss one).
- Anything with `--gpus gpu0,gpu1`: it needs two cards and will not work on one.
- Our DXVK or Wine launches, or the Vulkan layer in a game (`OPEN2GPU_AFR=1`): not useful on one card,
  and the layer is only tested on a stand-in driver.
- Overclocking, driver or kernel changes, anything as root.
- Benchmark numbers from commercial games whose terms forbid publishing them.

## 6. Report what you found

Open an issue on the repository's **Issues** tab and choose the **Bug report** form. Fill in:

- the card model, driver version, Vulkan version and Linux distribution from step 1;
- **Open2GPU version or commit** (`git rev-parse --short HEAD`);
- "Game or test program": write "test program";
- what you ran (step 2, 3 or 4) and what happened: error text, the failing test name, the message that
  confused you;
- the anti-cheat box: tick it only if it is true (and it must be: no anti-cheat).

Attach the app's diagnostics file if you can: `tools/app/open2gpu diagnostics --out diag` (or Help, Save
diagnostics). It removes home paths, user and host names and e-mail addresses; **read it before you attach
it**, and tell us if you find something private in it.

Please **do not** post your name or e-mail, home folder paths, hardware serials, account names or game
files. Reports about hiding from or getting around anti-cheat are closed without discussion.

## What good looks like after 30 minutes

You know whether it builds on your system, whether all default tests pass, whether the app describes
your PC correctly, and (optionally) your card's baseline number. You made no claim about two cards,
because you cannot test them.
