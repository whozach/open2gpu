"""Open2GPU: medians and IQRs of run.sh bench logs (create.log in ms, calls.log in ns per call).
SPDX-License-Identifier: MIT
"""
import sys, collections, statistics as st
for f in sys.argv[1:]:
    ms = f.endswith("create.log")
    d = collections.defaultdict(list)
    for l in open(f):
        a, k, v = l.split(); d[(k, a)].append(float(v))
    sc = 1e6 if ms else 1
    print(("create (ms)" if ms else "per call (ns)") + "  arms: N0 no manifest | M manifest present, env unset | L layer loaded, gate off")
    for k in sorted({k for k, _ in d}):
        for a in ("N0", "M", "L"):
            x = sorted(d[(k, a)]); q = st.quantiles(x, n=4)
            print(f"  {k:20s} {a:2s} n={len(x)} median={st.median(x)/sc:8.3f} IQR={(q[2]-q[0])/sc:7.3f} min={x[0]/sc:8.3f} max={x[-1]/sc:8.3f}")
