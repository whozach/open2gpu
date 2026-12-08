#!/usr/bin/env python3
"""Mutation check of the layer's frame owner and present path, with the fall back to GPU0 only:
each mutant below breaks one rule in layer/src/afr_layer.cpp or layer/src/routing.h;
layer_steps_test (testFrameOwners, testRouting, testPresentPath, on the fake driver) or
layer_logic_test (the layer's rule against the core's owners) must fail for every one. A mutant
that survives means a rule no test holds. No GPU, no Vulkan loader.

usage: python3 -I owner_mutants.py [BUILD_DIR]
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
ROUTING = "layer/src/routing.h"

# (name, file, original text, replacement), or (name, file, [(original, replacement), ...], None)
# for a rule held in two places; each original must occur exactly once.
MUTANTS = [
    ("the AFR rule: frame N on GPU (N + 1) % 2", ROUTING,
     "return (twin_ && (c_.frame & 1u)) ? Gpu::Gpu1 : Gpu::Gpu0;",
     "return (twin_ && !(c_.frame & 1u)) ? Gpu::Gpu1 : Gpu::Gpu0;"),
    ("the AFR rule: every third frame on GPU1", ROUTING,
     "return (twin_ && (c_.frame & 1u)) ? Gpu::Gpu1 : Gpu::Gpu0;",
     "return (twin_ && c_.frame % 3u == 1u) ? Gpu::Gpu1 : Gpu::Gpu0;"),
    ("a present does not end the frame", ROUTING, "void recordPresent() { c_.frame++; }", "void recordPresent() {}"),
    ("routing goes on after GPU0 only", LAYER_SRC, "    const bool on = rt.state == RouteState::On;\n",
     "    const bool on = rt.state != RouteState::Off;\n"),
    ("a frame's GPU kept into the next frame", LAYER_SRC,
     "        rt.frameGpu = -1;  // the next submit starts a new frame (src/frame_track.h)\n", ""),
    ("a GPU1 frame's present not crossed", LAYER_SRC, "        if (rt.frameGpu1) {\n            if (rt.state == RouteState::On)",
     "        if (false) {\n            if (rt.state == RouteState::On)"),
    ("a skipped crossing not counted", LAYER_SRC, "            if (!crossed) rt.crossSkipped++;\n", ""),
    ("stand-ins and a link made for a new swapchain while GPU0 only (both guards)", LAYER_SRC, [
        ("    if (ci && rt.state == RouteState::On) {\n        landable =",
         "    if (ci && rt.state != RouteState::Off) {\n        landable ="),
        ("        if (rt.state == RouteState::On) {\n            Route::SwapTwin st;",
         "        if (rt.state != RouteState::Lost) {\n            Route::SwapTwin st;")], None),
    ("a replayed submit counted on GPU1", LAYER_SRC,
     "(c.frameGpu == 1 && !rt.replayedOnGpu0 ? rt.routedGpu1 : rt.routedGpu0)++;",
     "(c.frameGpu == 1 ? rt.routedGpu1 : rt.routedGpu0)++;"),
    ("a GPU1 run, then replayed, counted on GPU0", LAYER_SRC,
     "rt.replayedOnGpu0 = r == VK_SUCCESS && !twinSubmitted;", "rt.replayedOnGpu0 = r == VK_SUCCESS;"),
    ("the twin's submit failing leaves routing on", LAYER_SRC,
     "                setRoute(rt, RouteState::Gpu0Only);\n                rt.note = \"GPU0 only: the twin's submit failed",
     "                rt.note = \"GPU0 only: the twin's submit failed"),
    ("the link failing leaves routing on", LAYER_SRC,
     "                setRoute(rt, RouteState::Gpu0Only);\n                rt.note = \"GPU0 only: the link failed\";",
     "                rt.note = \"GPU0 only: the link failed\";"),
]

TESTS = ["layer_steps_test", "layer_logic_test"]


def run(cmd, cwd=None):
    return subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp(prefix="o2g-owner-mutants-")
    src = os.path.join(work, "src")
    build = os.path.join(work, "build")
    if os.path.exists(src):
        shutil.rmtree(src)
    # the layer's build reads core/ and tools/ too
    for d in ("layer", "core", "tools/layerprobe", "tools/linktest"):
        shutil.copytree(os.path.join(REPO, d), os.path.join(src, d), ignore=shutil.ignore_patterns("build*"))
    originals = {}
    def pairs(old, new):
        return old if isinstance(old, list) else [(old, new)]

    for _, f, old, new in MUTANTS:
        path = os.path.join(src, f)
        originals.setdefault(f, open(path).read())
        for o, _ in pairs(old, new):
            n = originals[f].count(o)
            if n != 1:
                sys.exit(f"mutant text found {n} times in {f}: {o[:60]!r}")
    r = run(["cmake", "-S", os.path.join(src, "layer"), "-B", build, "-G", "Ninja"])
    if r.returncode:
        sys.exit("configure failed:\n" + r.stdout[-2000:])

    def build_and_test():
        b = run(["nice", "-n", "19", "ninja", "-C", build] + TESTS + ["VkLayer_open2gpu_afr"])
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
        text = originals[f]
        for o, n in pairs(old, new):
            text = text.replace(o, n)
        with open(path, "w") as out:
            out.write(text)
        why = build_and_test()
        with open(path, "w") as out:
            out.write(originals[f])
        print(f"{'caught  ' if why else 'SURVIVED'} {name}" + (f" ({why})" if why else ""))
        if not why:
            survived.append(name)
    print(f"owner_mutants: {len(MUTANTS) - len(survived)} of {len(MUTANTS)} caught")
    if len(sys.argv) <= 1:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if survived else 0


if __name__ == "__main__":
    sys.exit(main())
