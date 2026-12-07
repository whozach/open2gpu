# Patch series for the forks (hosting option B)

Open2GPU's changes to DXVK and vkd3d-proton can be published as patch series instead of fork
repositories. This folder holds them, one folder per fork. It is empty until a series is approved for
release; `scripts/check-patches.py` checks it (and `scripts/release-check.sh` runs that check).

## Layout

```
patches/
  README.md              this file
  dxvk/                  DXVK series: zlib, like the files it changes
  vkd3d-proton/          vkd3d-proton series: LGPL-2.1-or-later, like the files it changes
```

Each series folder holds exactly what `scripts/export-fork-patches.sh` writes, plus the upstream licence:

| File | What it is |
|---|---|
| `NNNN-*.patch` | the fork's own commits after the upstream commit, as `git format-patch` files |
| `series` | the patch file names, in the order they apply |
| `BASE` | the upstream commit the series applies to (`base`), the fork commit it gives (`head`), the count |
| `README.txt` | upstream URL and commit, licence of the patches, the apply command |
| `SHA256SUMS` | SHA-256 of the patches, `series`, `BASE` and `README.txt` |
| `LICENSE` | the upstream licence text, unchanged, from the upstream commit the series applies to |

Rules, checked by `scripts/check-patches.py`:

- Only our commits: every patch's author is a GitHub noreply address, there are no merge commits, and
  the series applies on top of the named upstream commit (the export script checks that the result is
  exactly the fork's tree).
- No private data: no home paths, no e-mail address other than a noreply address, nothing from the
  private scan blocklist, in the patch headers or the lines a patch adds.
- Licence per series: `dxvk` is zlib, `vkd3d-proton` is LGPL-2.1-or-later; `README.txt` says so and
  `LICENSE` is that licence's text. That is the licence of the project's own files. A patch is under the
  licence of the file it touches: a change to a bundled project inside a fork keeps that project's licence
  (dxil-spirv inside vkd3d-proton is MIT, the Khronos headers MIT), and such a patch says so in its message.
- Nothing else in a series folder, and `SHA256SUMS` matches.

## Making a series

```sh
scripts/export-fork-patches.sh --repo <fork checkout> --base <upstream commit> --head <fork branch> \
    --out patches/dxvk --upstream https://github.com/doitsujin/dxvk --license zlib
git -C <fork checkout> show <upstream commit>:LICENSE > patches/dxvk/LICENSE
scripts/check-patches.py
```

For vkd3d-proton use `--out patches/vkd3d-proton --upstream https://github.com/HansKristian-Work/vkd3d-proton
--license LGPL-2.1-or-later`.

## Text for a release made of patch series

### What this release is

This release is a **patch series**: text files that change DXVK and vkd3d-proton, plus the Open2GPU source files. It applies to the exact upstream commits named in `patches/README.md`.

**We ship:** the patches, the Open2GPU source, the license texts for each part, the upstream commit hash each patch applies to, and the commands to apply and build them.

**We do not ship:** compiled DXVK or vkd3d-proton files (DLLs), any game file, any NVIDIA driver file, Wine or Proton, or any tool that hides from, spoofs or bypasses anti-cheat. You build the files yourself, from upstream plus these patches.

**Licenses:** each patch is under the license of the file it touches: DXVK's files are under DXVK's zlib license, vkd3d-proton's own files under the GNU LGPL 2.1 or later, and a bundled project keeps its own (dxil-spirv inside vkd3d-proton is MIT); the rest of Open2GPU is MIT. Each patch says which one applies.

**Warning:** games with anti-cheat: see the README. Files you build from these patches carry the same risk as any modified graphics library.

We are not affiliated with the DXVK or vkd3d-proton projects, and they have not reviewed these patches.
