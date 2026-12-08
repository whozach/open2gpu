# Layer probe (`o2g_layer_probe`)

The smallest Vulkan program that turns the layer's alternate-frame path on:
the app for the first real-GPU runs of the layer. It is built with the layer
(`layer/CMakeLists.txt` includes this folder) and tested on the layer's fake
driver; it has not run on a GPU.

What it does per frame: acquire, clear the swapchain image to a colour that
encodes the frame number, submit (signalling a timeline semaphore, which the
layer needs for routing), present. Every n-th even frame the same command
buffer also copies a 32x32 square from the image's centre to a host buffer,
checked after the frame's fence. Odd frames are checked only with
`--check-all`: under the layer's 1:1 rule they run on GPU1, where only the
layer's content slice (`--content`, test driver only) replays the app's
commands, and a read-back keeps its frame on GPU0. Before and after the main frames it runs a ramp (2 s at
10 fps by default). One queue, one swapchain (FIFO, 3 images, B8G8R8A8 or
R8G8B8A8 unorm), no shaders, no NVML, no sysfs, no threads.

```
o2g_layer_probe [--afr=off|pass|hooks --layer-dir=<manifest folder>] [--no-timeline]
                [--frames=600] [--ramp-s=2] [--ramp-fps=10] [--surface=xcb|headless]
                [--width=1280] [--height=720] [--pci=0000:01:00.0] [--check-every=30]
                [--out=<folder>] [--preflight] [--content] [--scene=clear|copy|upload|staged|split]
                [--upload-every=6] [--check-all]
                [--lookup=<vkCommand>]
```

| Option | Meaning |
|---|---|
| `--afr=off` | the layer is not asked for (bring-up S0) |
| `--afr=pass` | `OPEN2GPU_AFR=1`: the layer loads and passes everything through (S1) |
| `--afr=hooks` | also `OPEN2GPU_AFR_TEST_HOOKS=1`: twin device and routing where the layer allows them (S2 with `--no-timeline`, S3 without) |
| `--layer-dir` | the folder with the layer manifest, set as `VK_ADD_IMPLICIT_LAYER_PATH` |
| `--pci` | the GPU the probe must see (`VK_EXT_pci_bus_info`); empty = the first one |
| `--check-every` | read back every n-th even frame; 0 = never |
| `--preflight` | the safety decision only: no Vulkan, exit 0 or 5 |
| `--content` | with `--afr=hooks`: also `OPEN2GPU_AFR_CONTENT=1`, the layer's content slice (GPU1 replays barriers, clears and image copies; test driver only, `docs/p5-gpu1-frame-content.md`) |
| `--scene=copy` | clear an offscreen image (one per slot, device-local memory) and copy it into the swapchain image, instead of clearing the swapchain image (`clear`, the default) |
| `--scene=upload` | one asset image (device-local); at frame 0 and every `--upload-every` frames a submit of its own clears it to that frame's colour (a one-off upload); every frame copies the asset into the swapchain image, so a frame shows the colour of the last update |
| `--scene=staged` | `upload` with the update as a copy from a host buffer the CPU wrote (a command the layer does not record on GPU1) |
| `--scene=split` | `copy` in two submits per frame: the clear, then the copy and present (the layer's per-frame routing) |
| `--upload-every` | 1..1000000, default 6: the asset's update interval (`upload`, `staged`) |
| `--check-all` | read back every n-th frame of either parity, not only even ones |
| `--lookup` | ask the device for one command by name after `vkCreateDevice` (JSON `lookupFound`); a test aid |

## Safety rules (decided before the Vulkan loader is loaded)

- The probe sets the layer's variables (`OPEN2GPU_AFR`,
  `OPEN2GPU_AFR_TEST_HOOKS`, `VK_ADD_IMPLICIT_LAYER_PATH`) for its own process
  only. If any of them is already in its environment, it refuses: then its
  parent (gamescope) has it too and would load the layer into its compositor.
  It also refuses when its parent process has the layer library mapped.
- It turns every other implicit layer off for itself
  (`VK_LOADER_LAYERS_DISABLE=~implicit~`,
  `VK_LOADER_LAYERS_ALLOW=VK_LAYER_OPEN2GPU_afr`).
- `--surface=xcb` (the default) runs only inside a headless gamescope
  (`GAMESCOPE_WAYLAND_DISPLAY` set): never a window on the desktop.
- Only the test driver may load unless two switches allow a real one. "Only
  the test driver" means `VK_DRIVER_FILES` (or `VK_ICD_FILENAMES`) lists
  nothing but manifests whose library is `o2g_fake_icd`, and
  `VK_ADD_DRIVER_FILES` is unset; anything else counts as real. A real driver
  needs `O2G_PROBE_REAL=1` **and** `O2G_PROBE_STOP_FILE=<path of the GPU stop
  flag>` naming a file that does not exist, and `--surface=xcb`. After
  instance creation, in test-driver mode, any GPU that is not the test
  driver stops the run.

## Outputs

`<out>/layer_probe.json` (written in every case once the arguments are valid
and the folder is writable) and `<out>/layer_probe.csv` (one row per presented
frame: `frame,phase,afr_gpu,acquire_ns,present_ns,present_result,checked,check_ok`;
times are `CLOCK_MONOTONIC`). The JSON holds the exit code and reason, the
arguments, the safety decision and its notes, the GPU (name, PCI address, the
PCI addresses shown), the swapchain, the frame counts, the pixel checks and,
when the layer was loaded, its counters from `o2gAfrLayerDumpJson`: `layer`
taken after `vkDeviceWaitIdle` and before anything of the device is destroyed,
`layerAfter` after `vkDestroyDevice` (its `counters.lastTeardown` is the
teardown record). `layer.device` ends with the route history
(`routeStateInitial`, `routeStateMin`, `routeStateMax`, `routeStateChanges`,
`routeChangesDropped`, `routeChanges[]` with each change's frame, from and to;
`layer/README.md`): S3 "routing on for the whole run" is initial 1, min = max
= 1, 0 changes.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | ok |
| 1 | a Vulkan call failed (not device lost), or the GPU lacks what the probe needs; also a frame the GPU did not finish in 10 s |
| 2 | bad arguments (no output files) |
| 3 | `VK_ERROR_DEVICE_LOST` from any call |
| 4 | a GPU0 frame read back with the wrong colour |
| 5 | refused by a safety rule |
| 6 | the GPU asked for (`--pci`) is not shown, or shows no PCI address |
| 7 | the JSON or CSV could not be written |
| 8 | SIGTERM or SIGINT: stopped between frames, torn down, outputs written |

A probe that hangs inside a driver call does not react to SIGTERM; the
bring-up plan's rule is to leave it alone and report it, not to kill it.

## Bring-up stage script (`run-stage.sh`)

One stage of the bring-up (S0 no layer, S1 pass-through, S2 twin without
routing, S3 routing 1:1): the probe between the GPU guard's pre and post
checks, inside a headless gamescope (`--surface=xcb`, for real GPUs) or on its
own (`--surface=headless`, the default, for the test driver: the probe refuses
a real driver on a headless surface, so real runs need `--surface=xcb`).
`--dry-run` prints every environment variable and the exact command and
starts or writes nothing.

```
run-stage.sh --stage=S0|S1|S2|S3 --testing-dir=<dir> --probe=<o2g_layer_probe>
             --layer-dir=<manifest folder> --out=<run folder> [--watch-port=<port above GPU1>]
             [--surface=headless|xcb] [--gamescope=<binary>] [--frames=600] [--timeout=120]
             [--pci=0000:01:00.0] [--real-ok-file=<file>] [--dry-run]
```

- gamescope (headless: the probe's own command) gets none of the layer's
  variables: the script refuses when the caller has any `OPEN2GPU_*`,
  `DISABLE_OPEN2GPU_AFR`, `VK_ADD_IMPLICIT_LAYER_PATH`, `VK_IMPLICIT_LAYER_PATH`,
  `VK_LOADER_LAYERS_*`, `VK_INSTANCE_LAYERS`, `O2G_PROBE_*` or `O2G_LAYER_*`,
  and removes them from gamescope's environment anyway (`env -u`). The probe
  sets the layer's variables for itself (`--afr`, `--layer-dir`); its
  real-driver switches (`O2G_PROBE_REAL=1`, `O2G_PROBE_STOP_FILE=<testing
  dir>/GPU_STOP`) and, for S2/S3, the layer's real-twin switches
  (`O2G_LAYER_REAL_OK_FILE`, default `<testing dir>/LAYER_REAL_OK`, and
  `O2G_LAYER_STOP_FILE`) go after gamescope's `--` through `env` (headless:
  on the probe's own `env`). The probe gets `--surface` too.
- Refused when the layer's manifest is installed in an implicit-layer folder
  (it would load into gamescope), while `<testing dir>/GPU_STOP` exists,
  without a valid single-GPU idle flag (`<testing dir>/tools/idle-flag.sh
  check` when that tool is there, else `<testing dir>/IDLE_GPU0_READY`; the
  old two-GPU `IDLE_PAIR_READY` does not count), or for S2/S3 without the OK
  file or without a two-GPU idle flag of this boot (`IDLE_PAIR_READY`: not
  the single-GPU flag's copy, its `boot_id` this boot's, at most `max_age_s`
  old; `docs/gpu1-unlock-impact.md`). A refusal script in `<testing dir>/tools`
  is asked first and its no kept: `pair-refuse.sh` for S2/S3
  (`PAIR_STAGE=full`) and for S0/S1 on the second GPU (`PAIR_STAGE=touch`),
  `single-gpu-refuse.sh` for the rest (and for every stage when
  `pair-refuse.sh` is not there). A run the guard marks invalid
  (`guard.invalid`) ends with exit 1 and `invalid=` in `run.log`.
- One GPU: while `<testing dir>/GPU1_IN_VM` (the second GPU handed to a
  virtual machine) or `<testing dir>/GPU1_VM_ONLY` exists, or when fewer
  than two GPUs are bound to the nvidia driver (the names in `$DRVDIR`,
  default `/sys/bus/pci/drivers/nvidia`; listed, no GPU file opened), S2
  and S3 (a twin on the second GPU), `--watch-port` and `--pci=<the second
  GPU>` (`$G1ADDR`, default `0000:07:00.0`) are refused: exit 2, nothing
  started, no run folder. S0 and S1 still run (the guard records whether a
  virtual machine was running). When `<testing dir>/tools/single-gpu-refuse.sh`
  exists it is asked first, as a correctness run (`RUN_KIND=correctness`,
  the script's arguments, the probe's flags and `--pci`); its refusal
  refuses the stage the same way. A dry run says which of these a real run
  would meet.
- The probe itself refuses `--afr=hooks` (exit 5, before any device) when
  the layer lists fewer than two GPUs below it.
- `timeout --signal=TERM`: it fires once, no `-k` (GNU timeout sends that
  TERM to the probe and to its own process group, so the probe may see it
  twice at the same moment). A probe still there 30 s later
  is reported in `STOP` (PIDs and their `/proc/<pid>/stat`) and left alone.
  When the timeout fires, `rc=124` stays (timeout's status) and the probe's
  own exit is recorded beside it from its `layer_probe.json` (one written in
  this run only): `probe_rc=8`, `probe_exit=stopped by signal` and
  `probe_stop=stopped by TERM` is a probe that ended on that TERM; `none`
  when it wrote nothing (timeout's status hides the probe's own then).
- The guard's game watch (`gpu-guard.sh watch <run folder> <pid>`) runs
  beside the run: a game that starts leaves `guard.invalid` in the run
  folder and sends the run one TERM (not a GPU fault: no `STOP`);
  `run.log` gets `guard_watch=` (0; 3 for a game; `ended` when the probe
  hung and the script stopped its own watch) and the exit is 1.
- With `--watch-port`, a side watch writes the port's link speed and width
  once a second (never GPU1's own) and follows the kernel journal, until the
  guard's post check has returned: its looks 2 s and 10 s after the run are
  in `side-watch.log`, which shows how long the port stays awake after it.
- The guard's printed text (pre and post) goes to the console and to
  `guard.txt`. A post check that returns 3 or more writes `STOP` in the run
  folder (`STOP: guard post rc=<n>` and the guard's `STOP` lines), as a
  refused start (`STOP: guard pre rc=<n>`) and a hung probe do; the testing
  folder's `GPU_STOP` is never written.
- The run folder gets `run.log`, `stage.json`, `guard.txt`, `probe.log`, the
  probe's JSON and CSV, and the side-watch logs. The runner holds the GPU
  slot; the script does not take it.
- What was run and when, recorded in the folder (no file times needed, so it
  survives a copy):
  - `run.log`: `stage=`, `commit=` (`--commit`, else the script's git),
    `probe_commit=`, `probe_sha256=`, `layer_commit=`, `layer_sha256=`,
    `surface=`, `gamescope_version=` (`none (headless)` without gamescope),
    `start_utc=`, `command:`, `guard_pre=`, `probe_start_utc=`,
    `probe_end_utc=`, `rc=` (or `hung`), `timed_out=` (only when the timeout
    sent its TERM), `probe_rc=`, `probe_exit=`, `probe_stop=` (after a
    timeout), `guard=`, `end_utc=`.
  - `stage.json` (`"format":"o2g-run-stage","version":1`): the same plus the
    arguments, with `times` (`stageStartUtc`, `probeStartUtc`, `probeEndUtc`,
    `stageEndUtc`, each also as `...UnixMs`) and `result` (`guardPre`, `rc`,
    `timedOut`, `probeRc`, `probeExit`, `signal` (`"TERM"` when the timeout
    sent it, else null), `probeStop`, `probeEnded`, `guard`); `args.surface`. Written when the stage starts and again when it
    ends; a stage stopped half-way leaves the first, with its end times null.
    The gap between two stages is the next one's `stageStartUnixMs` minus
    this one's `stageEndUnixMs`.
  - The commits are read from the files that run: the probe and the layer
    keep `o2g-source-commit=<commit>` as one string (`layer/src/source_commit.h`;
    the build writes the hash of HEAD, `-dirty` when tracked files differ,
    `unknown` without git). The layer's library is the one its manifest in
    `--layer-dir` names. `none`: a build from before the stamp (or a library
    the manifest names without a path). The probe's JSON (`build.commit`) and
    the layer's dump (`layer.build.commit`) carry the same commit.

`run_stage_test.sh` (ctest `layer_run_stage`) checks it with stand-ins for
gamescope, the probe, the guard, the port's sysfs folder (`O2G_STAGE_SYSFS`,
a test hook) and journalctl: every stage's dry run, xcb and headless (nothing
started or written, no layer variable before gamescope's `--` or on the probe's
command, TERM only), a headless run that starts no gamescope, the refusals,
the environment gamescope and the probe really get, a probe that ignores
TERM (the timeout's TERM, then `STOP`, no other signal), and the record: the commits
and hashes read from the stand-ins' files, `stage.json` parsed (quotes and a
backslash in the gamescope version), the times in order and matching their
milliseconds, the probe's run time and the gap to the next stage measured
from the records, a copied folder, a hung probe and a guard that stops the
stage before the probe; the guard's text in `guard.txt`, `STOP` on a post
check of 3 (with its lines; not on 2; never the testing folder's
`GPU_STOP`); a side watch still writing 2 s after the probe's end and gone
with the stage; a timeout with a probe that ends on the TERM (`rc=124`,
`probe_rc=8`) and one that dies of it with an older JSON in the folder
(`probe_rc=none`).

## Tests (no GPU)

- `probe_logic_test.cpp`: arguments (every bad form refused), the safety
  decision (inherited variables, the parent's map, gamescope, seven kinds of
  "not only the test driver", the two real-driver switches and the stop
  flag), the frame schedule and colours, the JSON and CSV writers.
- `layer_probe_test.cpp`: the probe binary on the system Vulkan loader with
  only the fake driver (`layer/tests/fake_icd.cpp` with its probe switches:
  PCI addresses, executed clears and copies, a corrupted copy, a lost device)
  and the layer, in the GPU-free sandbox of `layer/tests/run_loader_test.sh`.
  One fresh process per case: S0-S3 (layer off, pass-through, twin without
  routing, routing 1:1 with every GPU0 frame read back right through the
  layer), device lost with and without routing, a wrong read-back, the
  GPU order, a GPU kept for the twin, no PCI information, each inherited
  variable, xcb outside gamescope, the real-driver switches and stop flag, a
  parent with the layer loaded, SIGTERM, bad arguments, an unwritable output
  folder. Seen there: the loader sorts GPUs by PCI address below the layer
  (loader 1.4.363), so a driver that lists the second GPU first still leaves
  the layer showing 0000:01:00.0.
  Content cases (the fake driver's present log, `O2G_FAKE_ICD_PRESENT_LOG`,
  gives every presented image's colour and the count of commands that used
  another device's object): `--content --scene=copy` shows every frame's own
  colour, GPU1's included, with no misuse; the same without `--content`
  shows the 11 odd frames wrong (the check sees empty GPU1 frames);
  `--content` clearing the swapchain image; every frame read back (the
  read-back keeps each frame on GPU0); an unknown command looked up
  (`vkCmdO2gTestFutureCommand`, which only the fake driver has) stops the
  content path; routing off leaves it off. Per frame and across frames
  (`docs/p5-gpu1-frame-content.md` section 11): `upload` (every 6th and
  every 5th frame), `staged`, `split`, and `split` with every frame read
  back, each with every presented colour right.
