# Per-title profiles

AFR cannot be one switch for every game. A game whose GPU-written data from
one frame is read in the next needs that data copied to the other GPU, and
some games need more copying than the link can carry. So each title gets an
entry that says whether AFR is allowed, found by detection on a real run, not
guessed: the per-game profile approach of the drivers that shipped AFR
(background: the mirror-traffic research note). This page is the file format,
the loader's rules, how an entry is built from a detection run, and what the
render build and the app do with it.

Code: `core/profile/title_profile.{h,cpp}` (loader, writer, builder),
`core/profile/o2g_profile.cpp` (the tool), shared case files in
`core/profile/cases/`.

## The file

UTF-8 JSON, at most 1 MiB, at most 2048 titles, nesting at most 8 deep.

```json
{
  "format": "open2gpu-title-profiles",
  "version": 1,
  "titles": [
    {
      "id": "example-allowed",
      "name": "Example title A",
      "match": {"exe": "ExampleA.exe"},
      "api": "d3d11",
      "afr": "allowed",
      "reason": "",
      "copy_budget_mib": 16,
      "rules": {"render-target": "recompute", "texture": "copy"},
      "evidence": {
        "run": "runs/example-a/r4-detect",
        "detector": "step-f-v1",
        "log_sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        "frames": 1200,
        "frames_with_cross": 1180,
        "resources": 1,
        "max_reads": 1,
        "mib_per_frame": 3.6875,
        "max_copy_mib": 3.751,
        "classes_seen": ["texture"],
        "uncleared_first_reads": null,
        "mirrored_write_mib_per_frame": null,
        "simulated": false
      },
      "tested": "2026-12-01",
      "notes": "example data"
    }
  ]
}
```

(Example data, not a measurement.) Every key shown is required; there are no
optional keys and no others.

| key | type | rule |
|---|---|---|
| `format` | string | exactly `open2gpu-title-profiles` |
| `version` | integer | `1`; a reader refuses any other version |
| `titles[].id` | string | 1-64 of `a-z 0-9 -`, not starting or ending with `-`; unique in the file |
| `name` | string | 1-80 characters, shown to people |
| `match.exe` | string | the executable's file name only (no `/ \ :` or wildcard characters), compared ASCII case-insensitively; at most 255 bytes; `match` has no other key in version 1 |
| `api` | string | `d3d9`, `d3d10`, `d3d11`, `d3d12`, `vulkan`, `opengl`; the pair (exe, api) is unique in the file |
| `afr` | string | `allowed`, `refused` or `untested` |
| `reason` | string | 0-400 characters; required for `refused`, empty for `allowed` |
| `copy_budget_mib` | number or null | 0-4096: MiB per displayed frame, total, that may be copied between the GPUs for cross-frame data (both directions; the copy of GPU1's finished frame to the display GPU is not counted). `null` = the render build's default, which is 0 in version 1 (no copies) |
| `rules` | object | resource class -> `copy`, `recompute` or `refuse`; a class not listed is `copy` (the strict default) |
| `evidence` | object or null | the detection run the entry was built from; required for `allowed`, null for `untested` |
| `tested` | string | `""` or a date `YYYY-MM-DD` |
| `notes` | string | 0-400 characters |

Text fields (`name`, `match.exe`, `reason`, `notes`) must not contain
control characters (U+0000-001F, U+007F-009F) or characters that hide or
reorder text (U+200E, U+200F, U+202A-202E, U+2066-2069, U+2028, U+2029,
U+FEFF, U+061C), and must not start or end with a space.

**Resource classes** (from the D3D11 bind flags step F logs, first match
wins): `depth-stencil` (DSV), `render-target` (RTV), `uav-texture`,
`stream-out` (buffer with SO), `uav-buffer`, `texture`, `buffer`, `other`
(no bind flags or an unknown kind).

**Actions:** `copy` = the writer's contents go to the other GPU whenever the
next frame runs there; `recompute` = each GPU writes its own every frame (no
copy); `refuse` = this class keeps the title on one GPU (only in a `refused`
entry).

**Evidence:**

| key | rule |
|---|---|
| `run` | the run folder, relative to the runs root (`A-Z a-z 0-9 . _ - /`, no leading `/`, no `.` or `..` part) |
| `detector` | `step-f-v1` |
| `log_sha256` | 64 lowercase hex digits: SHA-256 over each step F log file of the run (sorted by relative path) as `<relative path>\n<size>\n<bytes>` |
| `frames`, `frames_with_cross`, `resources`, `max_reads` | integers from the run's summary line; `frames_with_cross <= frames` |
| `mib_per_frame` | the summary line's average MiB per frame |
| `max_copy_mib` | the worst case: every resource that crossed, in one frame (each logged size rounded up by 1 KiB, as the log rounds down) |
| `classes_seen` | the classes of the resources that crossed, sorted, unique |
| `uncleared_first_reads` | integer or null: render targets and UAVs first read in a frame without a prior clear (a later counter; null until the detector reports it) |
| `mirrored_write_mib_per_frame` | null or `{"constant", "vertex-index", "texture", "persistent"}` numbers: CPU writes mirrored to both GPUs per frame, by class (a later counter) |
| `simulated` | must be `false`; `true` rejects the file |

The two later counters are recorded only; no rule uses them yet.

## Consistency rules

A file is taken whole or not at all. The loader rejects it, with the JSON path
of the first fault (for example `$.titles[0].copy_budget_mib: below the
evidence's max_copy_mib`), when:

- it is not UTF-8, starts with a byte order mark, has text after the document,
  a duplicate key, an unknown or missing key, a wrong type, a number with a
  leading zero, `NaN`, a lone surrogate escape, or is over a size or depth
  limit;
- an `allowed` entry has no evidence, a non-empty reason, a `refuse` rule,
  fewer than 100 detected frames, a class in `classes_seen` whose rule is not
  `copy`, or copies with no budget or a budget below `max_copy_mib`;
- a `refused` entry has no reason; an `untested` entry has evidence or rules;
- evidence counts disagree (no resources but frames with crossings, more
  classes than resources, ...) or `simulated` is not `false`;
- two entries share an id, or an exe (ignoring ASCII case) and API.

## Building an entry from a detection run

Run the title with the DXVK fork's step F detection on, in AFR mode (run R4 of
docs/dxvk-real-game-plan.md), then:

```sh
o2g_profile build --runs-root RUNS --run p2/title-r4 --id title-id --name "Title" \
  --exe Title.exe --api d3d11 --budget-mib 16 --tested 2026-12-10 --into titles.json --out titles.json
```

The tool reads every `*.log` below the run folder that has step F lines and
needs exactly one summary line, at least 100 frames, and one crossing line per
counted resource. A log from logical owners on one GPU (`O2G_AFR=logical`,
docs/logical-owner-mode.md) gives no entry: its counts are for diagnosis. It writes `allowed` when nothing crossed or `max_copy_mib`
fits the budget; otherwise `refused`, with the numbers in the reason. Classes
seen crossing get `copy`, the others `recompute`. `--budget-mib none` writes
`null` (0). `--into` replaces an entry with the same id and keeps the others;
the result is loaded back before it replaces the file.

It refuses (exit 7, nothing written) a run folder that is SIMULATED by the
rehearsal's rule (docs/rehearsal.md): a `SIMULATED` file in the folder, below
it or in a folder between it and the runs root, or `"simulated"` set to
anything but false, 0, null, "", "false" or "no" in a `summary.json`,
`run.json` or `run-meta.json` below it.

The tool also reads these two counters, one line each, when a detector reports them:

```
O2G: step F clear check: <n> render targets/UAVs first read without a prior clear
O2G: mirrored writes per frame: constant <x> MiB, vertex-index <x> MiB, texture <x> MiB, persistent <x> MiB
```

## Checking a file

```sh
o2g_profile check titles.json                    # the loader's rules
o2g_profile check titles.json --runs-root RUNS   # and every entry's evidence
o2g_profile decide titles.json --exe Title.exe --api d3d11
o2g_profile decide --exe Title.exe --api d3d11   # the file in O2G_TITLE_PROFILES, as the render build reads it
```

With `--runs-root` each entry's run folder must exist (exit 2), must not be
SIMULATED (exit 7) and its step F logs must give the recorded hash and counts
(exit 1). Exit codes: 0 ok, 1 invalid or mismatch, 2 unusable run folder, 7
simulated, 64 usage.

## What the render build and the app do

- The render build reads one file, the path in `O2G_TITLE_PROFILES`. It does
  not search anywhere else. It splits a title only when the entry for its exe
  and API says `allowed`. No file, an invalid file, no entry, `untested` or
  `refused` all mean one GPU. The core's `decideFromEnv` does exactly this;
  calling it from the layer and the forks is a later step.
- `refused` is a decision, not a warning: the title still starts, on one GPU.
  The app shows the reason and offers no override in version 1.
- The app keeps the user's copy and passes its path in `O2G_TITLE_PROFILES`.
  It never passes values from the file as separate settings.
- Any reader of the format must accept every `ok-*.json` and reject every
  `bad-*.json` in `core/profile/cases/` (`expected.tsv` lists them with the
  JSON path the core loader reports; `make_cases.py` writes them).

## Tests

`ctest`: `o2g_profile_tests` (the case files, SHA-256 known answers, round
trips, the log reader on lines from a real detection run, the builder's
decisions and refusals, the SIMULATED rule, logical-owner logs, the size and depth limits, 20,000
randomly mutated files and every truncation: no crash, and an accepted file
always passes the entry rules and round-trips), `o2g_profile_cli` (the tool
on fake run folders: build, merge, evidence check, edited or missing logs,
three kinds of SIMULATED marker, a logical-owner log, usage) and `o2g_profile_mutants` (51 broken
versions of the loader and builder; the tests must fail on each; label `mutants`, run with
`O2G_MUTANTS=1 ctest -L mutants`).
