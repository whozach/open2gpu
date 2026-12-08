# Running a real D3D11 title on the DXVK fork (plan, no runs yet)

> This describes code in a fork that is not published yet.

Scope: a Windows D3D11 program under Proton's Wine on Linux, with the fork's `d3d11.dll` and `dxgi.dll` (branch `o2g/afr`, see `dxvk-afr-plan.md` section 7). First titles: standalone, DRM-free benchmarks from the Tier 1 list (Unigine Heaven 4.0 Basic first, then Valley and GravityMark). Programs that need the Steam client running are out of scope for this plan (see "Not covered").

## 1. Hard rules (apply to every run)

- **No changes to Steam:** no files in the Steam folder or any Steam library, no launch options, no `compatdata` prefixes, no Steam config. Proton's `files/bin/wine` is only *executed*, never modified.
- **No anti-cheat and no online games**, not even to "just start" them. The excluded list in the titles file is final.
- **No injection** into, hooking of, or screen capture of any running process. We start our own process in our own prefix, and nothing else.
- **Our own prefix per title** (`WINEPREFIX=<work dir>/prefix-<title>`). Never point `WINEPREFIX` at a Steam/Proton prefix.
- **Headless only:** the program runs inside `gamescope --backend headless`, with `DISPLAY` and `WAYLAND_DISPLAY` unset. Kill the run at once if any window appears on a real monitor.
- **Cleanup by our own PIDs** (the `timeout` child, then `wineserver -k` with *our* `WINEPREFIX`). Never use `pkill`/`killall`/`pgrep`-kill on anything matching wine, proton or steam: that would hit other Proton games.
- About 4 GB VRAM per GPU at most, and no sudo or system installs. Downloads only with the maintainer's OK. Install into the work directory, never system-wide.
- Timing runs only in a GPU slot; correctness runs between slots, per the GPU queue rules.

## 2. Install (per title, all inside the work directory)

```
work=<work dir>/<title>                  # e.g. .../heaven
export WINE=<Proton Experimental>/files/bin/wine
export WINEPREFIX=$work/prefix           # created on first use
mkdir -p $work
# 1. Install the title into the prefix (Heaven: Inno Setup installer, silent mode):
#    gamescope headless + $WINE <installer>.exe /VERYSILENT /SUPPRESSMSGBOXES /DIR="C:\heaven"
#    (installer flags: standard Inno Setup; Heaven's own use of them is not tested yet)
# 2. Put the fork's DLLs where only this prefix sees them:
cp <fork>/out/win64/bin/{d3d11,dxgi}.dll $WINEPREFIX/drive_c/windows/system32/
export WINEDLLOVERRIDES="d3d11,dxgi=n"   # native (ours) instead of Wine's wined3d
```

- 32-bit programs (for example Heaven 4.0 and Valley 1.0, whose game exes are PE32) need the fork's win32 build (`meson setup build.win32 --cross-file build-win32.txt`, output `out/win32/bin`). Its DLLs go into the prefix's `drive_c/windows/syswow64`, and the 64-bit ones into `system32`. The control prefix gets Proton's `i386-windows` DXVK DLLs the same way. Check the exe with `file` before the first run: a DLL of the wrong width is skipped silently and Wine's wined3d is used instead.
- **Control (upstream DXVK):** a second prefix with Proton's own DXVK DLLs (`<Proton>/files/lib/wine/dxvk/x86_64-windows/{d3d11,dxgi}.dll`, copied, not linked) and the same override. This compares against the DXVK the owner's games normally use.
- **Fallback:** with `O2G_AFR` unset the fork behaves like upstream DXVK 3.2. There is no second device or tee, the link extensions and queue are not enabled, and nothing is logged unless an `O2G_*_CSV` variable is set. Removing the override (`WINEDLLOVERRIDES` unset) falls back to Wine's own wined3d.

## 3. Environment per run

| Variable | Values | Use |
|---|---|---|
| `O2G_AFR` | unset, `1` (second device idle), `broadcast`, `afr` | mode |
| `O2G_CROSS` | `link` (default), `staging`, `0` | how GPU1 frames reach GPU0 in `afr` |
| `O2G_SPLIT` | `a:b` | AFR frame split (default 1:1) |
| `O2G_FRAMES_CSV` | path (Wine `Z:` form) | `frame,present_ns,gpu,present_call_ns,gpu_done_ns` per presented frame |
| `O2G_DETECT` | `1` | step F v1 log: reads of data only the other GPU has (count and bytes) |
| `O2G_PACER` | unset = `tick`, `tick`, `ema`, `off` | `afr` only. `tick`: each present is released on the next free tick of a fixed grid at `O2G_PACER_HZ` (at most one present per tick; the app thread waits at most one period). Without `O2G_PACER_HZ`, nothing is held. `ema` is not part of the fork: it is logged, and nothing is held. Unknown values are logged as an error, and nothing is held. End-of-run line: `O2G: pacer tick at <hz> Hz: <n> of <m> presents held, avg/max ms` |
| `O2G_PACER_HZ` | 1..1000 | tick rate for `O2G_PACER=tick` (e.g. the display refresh). Unset = no grid |
| `O2G_GENTLE_EXIT` | unset, `1` (500 ms), `<ms>` (max 5000) | at device release: drain both GPUs, keep them idle for that long, then destroy the link and GPU1's device (logs `O2G: gentle teardown`). Has no effect when the process exits without releasing the device (DLL detach) |
| `DXVK_LOG_PATH` | directory | DXVK and O2G log lines (`O2G:` prefix) |
| `DXVK_HUD` | unset | no overlay (it would change the image) |
| `O2G_VERIFY_CSV` | do **not** set | needs frame-locked expected hashes, which a real title has no way to give |

Launch (same shape as `tools/d3d11smoke/run-wine.sh`):

```
env -u DISPLAY -u WAYLAND_DISPLAY timeout -k 5 <limit> \
  gamescope --backend headless -W 2560 -H 1440 -w 2560 -h 1440 -- \
  sh -c '"$WINE" "C:\heaven\..." <title args>; rc=$?; echo "title exit=$rc"; "$WINESERVER" -k; exit $rc'
```

Headless gamescope 3.17 segfaults on exit (known, harmless). Trust the `title exit=` line, not gamescope's exit code.

## 4. Run matrix for the first title

| # | Prefix | Env | Purpose |
|---|---|---|---|
| R0 | control (Proton's DXVK) | none | the title works headless at all; its own score/fps |
| R1 | fork | `O2G_AFR` unset | the fork without O2G equals R0 (score within noise) |
| R2 | fork | `O2G_AFR=broadcast` | every call mirrored; GPU0 output unchanged; lists unmirrored calls |
| R3 | fork | `O2G_AFR=afr` | AFR with the link; the real test |
| R4 | fork | `O2G_AFR=afr O2G_DETECT=1` | which resources cross between GPUs per frame (AFR-safety, not timing) |
| R5 | fork | `O2G_AFR=afr O2G_CROSS=0` | upper bound (GPU0 shows stale frames on purpose; image NOT judged) |

Correctness first (R0–R2 and R4, short runs), then timing (R0, R1, R3 and R5, in a GPU slot, 3 repeats).

## 5. Pass/fail checks (no frame hash available)

| Check | How | Pass |
|---|---|---|
| No crash | `title exit=` line; the title's own log/score file exists | exit 0 (or the title's normal code), score written |
| No DXVK/O2G errors | count of `err:` lines in the DXVK logs; `O2G: ... cannot mirror` warnings; `frame link not available` | no `err:`; R2/R3: unmirrored list recorded (any entry = known gap, report it); link up in R3 |
| No kernel GPU errors | `journalctl -k` over the run window | no Xid, no AER, nothing new on the GPUs' root ports |
| Frames presented | frame CSV row count and duration; `gpu` column | R3: both GPU indices present in the split's ratio (`O2G: afr summary` line agrees) |
| Both GPUs worked | NVML samples (`tools/bench`) during the run | R3: GPU1 busy well above its idle level; GPU0 not the only busy one |
| No visible corruption | **headless snapshots** of GPU0's presented image (see below) at fixed frame numbers, R1 vs R3 | no black/blank frames, no garbage blocks, GPU1-rendered frames look like GPU0-rendered neighbours; the title's flythrough is time-based, so compare by eye and by simple image statistics, not by hash |
| AFR safety | R4: `O2G: step F detection summary` line plus the `O2G: step F:` lines | recorded for the title (number of resources and MiB per frame that cross); not pass/fail yet |

Snapshots: a real title cannot be screenshotted from outside without capturing another process (not allowed), and gamescope's headless screenshot path is not tested. So the fork does it itself: `O2G_SNAPSHOT=<frame list>` (e.g. `600,601,1200,1201`) reads the presented back buffer back at those frames, after a GPU1 frame has crossed to GPU0, and writes `snap-<frame>.ppm` (8-bit RGB) into `O2G_SNAPSHOT_DIR` (default `DXVK_LOG_PATH`). It also logs `O2G: snapshot frame <n> <W>x<H> mean_rgb <r> <g> <b> black_share <s> -> <path>` for scripts. It works with `O2G_AFR` unset too, so R1 and R3 can be compared, and costs one readback per listed frame. Choose frames with alternating owners so that both GPUs' frames are covered. Status: built, CPU-tested (pixel conversion, statistics, file format); the GPU check runs with the step F check in the next slot.

## 6. Output each run leaves (for the pass/fail scripts)

`<run>/stdout.log` (title output and the `title exit=` line), `<run>/dxvk/*.log` (`O2G:` lines: `afr summary`, `frame link up`, `frame link: N GPU1 frames sent`, `step F detection summary`, `cannot mirror`), `<run>/frames.csv`, `<run>/gpu.csv` (NVML via `tools/bench`), `<run>/snap-<frame>.ppm` plus its `O2G: snapshot` log line, plus the kernel log lines over the run window.

## 7. Not covered here

- Programs that need the Steam client (Steamworks DRM, most Steam games): starting them outside Steam does not work, and starting them through Steam would mean launch options or Proton's own prefix (both ruled out above). This needs its own decision.
- D3D9/D3D12 titles, Windows-native runs.
