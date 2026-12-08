# D3D12 run environment (VKD3D-Proton)

Two small scripts for real-game D3D12 runs. Both arms of a pair, R0 (Proton's own VKD3D-Proton) and R1 (the
fork with `O2G_AFR` unset), must run on the same descriptor path, and the run folder must show which path
that was. This is the D3D12 version of the D3D11 rule (`dxvk.enableDescriptorHeap = False` and
`dxvk-info.txt`). The reason is in [docs/d3d12-phase-p4.md](../../docs/d3d12-phase-p4.md), section 2a.

| Script | What it does |
|---|---|
| `vkd3d-env.sh` | Source it, then call `vkd3d_run_env <run folder>`. It adds `no_descriptor_heap` to `VKD3D_CONFIG` (flags already there are kept, never added twice) and sets `VKD3D_DEBUG=info` unless set (the path line is an INFO line). It points `VKD3D_LOG_FILE` at `<run folder>/vkd3d.log` and writes `vkd3d-config.txt` |
| `vkd3d-info.sh <vkd3d.log> [d3d12core.dll] [version file]` | After the run: prints `vkd3d_config`, `no_heap_flag`, `descriptor_path` (`heap`, `descriptor-buffer`, `descriptor-sets` or `unknown`, read from VKD3D-Proton's own log lines), `heap_line`, `path_lines`, `dll_kind` (`open2gpu-fork` when the DLL carries the fork's `O2G: ` log texts), `dll_sha256` and `proton_vkd3d` (first line of Proton's `files/lib/wine/vkd3d-proton/version`). Write it to `vkd3d-info.txt` |
| `vkd3d-info.sh --compare <R0 info> <R1 info>` | Exit 0 only when both arms set the flag and used the same known path, and that path is not the heap path. Otherwise it prints why ("not comparable: ...") and exits 1 |

In a runner:

```sh
. tools/d3d12run/vkd3d-env.sh
vkd3d_run_env "$out"                  # before the game starts, in both arms
# ... the run ...
bash tools/d3d12run/vkd3d-info.sh "$out/vkd3d.log" "$prefix_system32/d3d12core.dll" "$proton/files/lib/wine/vkd3d-proton/version" > "$out/vkd3d-info.txt"
```

Both scripts read and write files only; they touch no device. Test: `tools/d3d12run/test_vkd3d_info.py`
(ctest `d3d12run_vkd3d_info`; mutation check `d3d12run_vkd3d_info_mutants`, label `mutants`).
