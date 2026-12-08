#!/usr/bin/env python3
"""Mutation check of the layer's "O2G:" log lines (OPEN2GPU_LOG): each mutant below breaks one
rule in layer/src/afr_layer.cpp or layer/src/log_line.h; layer_steps_test (testLogLines, on the
fake driver) or layer_logic_test must fail for every one. A mutant that survives means a rule no
test holds. No GPU, no Vulkan loader: the tests are the loader and the driver.

usage: python3 -I log_mutants.py [BUILD_DIR]
  BUILD_DIR: a scratch folder (default: a new temporary one); the layer's sources are copied
  there, so the checkout is never changed.
SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LAYER = os.path.dirname(HERE)
REPO = os.path.dirname(LAYER)
LAYER_SRC = "layer/src/afr_layer.cpp"
LOG_SRC = "layer/src/log_line.h"

# (name, file, original text, replacement); each original must occur exactly once.
MUTANTS = [
    ("lines written with OPEN2GPU_LOG unset", LAYER_SRC,
     'const LogLevel log = parseLogLevel(std::getenv("OPEN2GPU_LOG"));',
     "const LogLevel log = LogLevel::Lines;"),
    ("present hook added at level 1", LAYER_SRC,
     "d->timePresents = !d->active && inst && inst->log == LogLevel::Presents;",
     "d->timePresents = !d->active && inst && inst->log != LogLevel::Off;"),
    ("present hook missing at level 2", LAYER_SRC,
     'if (d->timePresents && !std::strcmp(pName, "vkQueuePresentKHR")) return FN(TimedPresent);', ""),
    ("layer's own semaphores not counted", LAYER_SRC, "    gOwnSemaphores++;\n", ""),
    ("layer's own device not counted", LAYER_SRC,
     "if (r == VK_SUCCESS && twin != VK_NULL_HANDLE) gOwnDevices++;", ""),
    ("added extensions not counted", LAYER_SRC, "gExtAdded += d->gameExtAdded.size();", ""),
    ("present result not recorded", LAYER_SRC,
     "VkResult r = seen(d->next.QueuePresentKHR(queue, pPresentInfo));\n    gPresents++;\n    return r;",
     "VkResult r = d->next.QueuePresentKHR(queue, pPresentInfo);\n    gPresents++;\n    return r;"),
    ("log file not written", LAYER_SRC, "if (gLogFd >= 0) writeAll(gLogFd, p, n);", ""),
    ("stderr not written", LAYER_SRC, "    writeAll(2, p, n);\n    std::lock_guard lk(gLogFileLock);",
     "    std::lock_guard lk(gLogFileLock);"),
    ("no end line at unload", LAYER_SRC, "if (gLogLive.load() == 0) return;", "return;"),
    ("device line missing", LAYER_SRC,
     "if (inst && inst->log != LogLevel::Off) logDevice(*inst, physicalDevice, pCreateInfo, *d, r);", ""),
    ("quotes not escaped", LOG_SRC, "if (c == '\"' || c == '\\\\')", "if (false)"),
    ("control bytes not escaped", LOG_SRC, "else if (c < 0x20 || c >= 0x7f)", "else if (false)"),
    ("quantile above the largest gap", LOG_SRC, "*ns = i < kBuckets && edge < mx ? edge : mx;",
     "*ns = i < kBuckets ? edge : mx;"),
    ("level 2 parsed as off", LOG_SRC, 'if (!std::strcmp(v, "2")) return LogLevel::Presents;', ""),
]

TESTS = ["layer_steps_test", "layer_logic_test"]


def run(cmd, cwd=None):
    return subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp(prefix="o2g-log-mutants-")
    src = os.path.join(work, "src")
    build = os.path.join(work, "build")
    if os.path.exists(src):
        shutil.rmtree(src)
    # the layer's build reads core/ and tools/ too
    for d in ("layer", "core", "tools/layerprobe", "tools/linktest"):
        shutil.copytree(os.path.join(REPO, d), os.path.join(src, d), ignore=shutil.ignore_patterns("build*"))
    originals = {}
    for _, f, old, _ in MUTANTS:
        path = os.path.join(src, f)
        originals.setdefault(f, open(path).read())
        n = originals[f].count(old)
        if n != 1:
            sys.exit(f"mutant text found {n} times in {f}: {old[:60]!r}")
    r = run(["cmake", "-S", os.path.join(src, "layer"), "-B", build, "-G", "Ninja"])
    if r.returncode:
        sys.exit("configure failed:\n" + r.stdout[-2000:])

    def build_and_test():
        b = run(["ninja", "-C", build] + TESTS + ["VkLayer_open2gpu_afr"])
        if b.returncode:
            return "build failed"
        for t in TESTS:
            if run([os.path.join(build, t)]).returncode:
                return f"{t} failed"
        return None

    if build_and_test() is not None:
        sys.exit("the unchanged sources fail their tests; fix that first")
    survived = []
    for name, f, old, new in MUTANTS:
        path = os.path.join(src, f)
        with open(path, "w") as out:
            out.write(originals[f].replace(old, new))
        why = build_and_test()
        with open(path, "w") as out:
            out.write(originals[f])
        print(f"{'caught  ' if why else 'SURVIVED'} {name}" + (f" ({why})" if why else ""))
        if not why:
            survived.append(name)
    print(f"log_mutants: {len(MUTANTS) - len(survived)} of {len(MUTANTS)} caught")
    if len(sys.argv) <= 1:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if survived else 0


if __name__ == "__main__":
    sys.exit(main())
