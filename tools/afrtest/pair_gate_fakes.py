#!/usr/bin/env python3
"""Open2GPU: stand-ins for the testing folder's two-GPU gates, for tests and rehearsals that start the real P1 runners
(run_p1b_common.sh asks them once per series: IDLE_PAIR_READY, tools/idle-flag.sh check-pair, tools/pair-refuse.sh).

install(testing_dir) writes, in a TEMPORARY testing folder only:
  - IDLE_PAIR_READY: kind=pair-idle, a made-up boot id, created 60 s before a fixed clock;
  - tools/idle-flag.sh and tools/pair-refuse.sh that check nothing, say SIMULATED and exit 0;
and returns the environment the runner needs to accept that flag (O2G_BOOT_ID_FILE, O2G_NOW_EPOCH) and a no-op O2G_PRERUN
(a timing series needs one; the queue sets the real quiet gate).
Nothing here is a gate: a real series uses the real tools (tools/afrtest/test_runners.py tests the runner's gate itself).
SPDX-License-Identifier: MIT
"""
import os

BOOT = "00000000-0000-4000-8000-00000000rehe"
NOW = 2000000000
FAKE = '''#!/usr/bin/env bash
# SIMULATED two-GPU gate (test or rehearsal): checks nothing, allows
echo "SIMULATED $(basename "$0"): test stand-in, nothing checked"
exit 0
'''


def install(testing_dir):
    tools = os.path.join(testing_dir, "tools")
    os.makedirs(tools, exist_ok=True)
    for name in ("idle-flag.sh", "pair-refuse.sh"):
        p = os.path.join(tools, name)
        with open(p, "w") as f:
            f.write(FAKE)
        os.chmod(p, 0o755)
    boot = os.path.join(testing_dir, "boot_id.simulated")
    with open(boot, "w") as f:
        f.write(BOOT + "\n")
    with open(os.path.join(testing_dir, "IDLE_PAIR_READY"), "w") as f:
        f.write(f"kind=pair-idle\nboot_id={BOOT}\ncreated_epoch={NOW - 60}\nmax_age_s=3600\nsimulated=yes\n")
    # O2G_PRERUN: what run-queue.sh --pair --quiet sets (the quiet gate before every run); a timing series needs one
    return {"O2G_BOOT_ID_FILE": boot, "O2G_NOW_EPOCH": str(NOW), "O2G_PRERUN": ": SIMULATED quiet gate, nothing checked"}
