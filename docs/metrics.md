# Measurement file formats

The test programs, the bench and the desktop app write and read the same three files, so their numbers
can be compared. Columns are only ever added at the end: read them by their header names.

## Frame times (`frames.csv`)

CSV with the header `frame,present_ns,gpu`, one row per shown frame (per finished frame for programs
without a window).

- `frame`: the frame number.
- `present_ns`: `CLOCK_MONOTONIC` time in nanoseconds when the frame was shown or finished.
- `gpu`: the GPU that rendered the frame (0 or 1; -1 if unknown).

A program may add columns after these three. The live frame feed the app reads is described in
[frame-feed.md](frame-feed.md).

## GPU samples (`gpu.csv`)

CSV with the columns `t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w`,
sampled at 10 Hz. A value that is not measured is left empty. The bench adds `clk_gr_mhz,temp_c` and the
PCIe error counters `aer_cor_dev,aer_cor_port,aer_nonfatal_port,aer_fatal_port` after these; which GPU is
read and how often follows [nvml-policy.md](nvml-policy.md).

## Summary (`summary.json`)

JSON with:

- `avg_fps`, `p50_ms`, `p95_ms`, `p99_ms` (frame interval percentiles), `fps_1pct_low`, `fps_0p1pct_low`;
- `stutter_ratio`: the share of frames whose interval is more than 1.5 times or less than half the
  median interval;
- per GPU: `util_avg`, `pcie_tx_avg_mbs`, `pcie_rx_avg_mbs`;
- `config`: resolution, scene, mode (`single` or `afr`) and the list of GPUs;
- `driver`: the driver version.

For alternate-frame rendering the summary also has `interval_cv` (the standard deviation of the frame
intervals divided by their mean) and `runts` (frames whose interval is less than half the median).
Tools may add more fields; the [glossary](glossary.md) explains the words.
