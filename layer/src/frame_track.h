// Open2GPU layer: where a frame's submits run, and which GPU holds an image's
// current contents. Pure logic, no Vulkan calls. SPDX-License-Identifier: MIT
//
// Two rules of docs/p5-gpu1-frame-content.md (sections 5 and 6):
//
// 1. Per-frame routing. Every submit of a frame runs on the frame's GPU. The
//    frame's GPU is chosen at its first submit (the alternate-frame rule,
//    unless GPU1 cannot run that submit). A later submit of a GPU1 frame that
//    GPU1 cannot run moves the whole frame to GPU0: the frame's earlier game
//    command buffers run on GPU0 first ("catch-up"), so GPU0 has the frame's
//    first half. Catch-up needs those command buffers unchanged since their
//    submit; if one was recorded again, the frame is split (counted, and the
//    present is not crossed). A frame chosen for GPU0 keeps every later
//    submit on GPU0, even one GPU1 could run.
//
// 2. Contents across frames. The layer records which images (and buffers in
//    device memory, under their own keys) each command
//    buffer reads and writes (only the commands it understands). At submit
//    it knows, per image, whether GPU0's and GPU1's copies are current:
//    - a submit that would read an image whose copy on GPU1 is out of date
//      cannot run on GPU1 (its frame stays on, or moves to, GPU0);
//    - a submit that writes an image whose contents live across frames runs
//      on both GPUs ("broadcast"), so a one-off upload reaches both copies.
//      An image lives across frames ("kept") once it was read in a frame
//      before that frame wrote or discarded it. Before the first present
//      (warm-up) every submit runs on both. In a GPU1 frame, a write to an
//      image not yet seen to be per-frame (never fully rewritten at the start
//      of a frame) also runs on both, so GPU0, the fallback, never misses it.
//    - a command the layer does not understand may write any image: when it
//      runs on GPU0 only, every image's GPU1 copy becomes out of date.
//    GPU0 runs every frame that GPU1 cannot, so GPU0's copies are out of date
//    only when an image the layer took for per-frame was written on GPU1
//    alone; such a read on GPU0 is counted (copy-across is not built).
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace o2g::layer {

enum class Use : uint8_t {
    Discard,  // contents become undefined (a barrier from VK_IMAGE_LAYOUT_UNDEFINED)
    Write,    // every texel written (a clear of all mip levels and layers)
    Modify,   // some texels written; the rest keep their contents (copy destinations, partial clears)
    Read,     // read (copy sources)
};

struct ImageUse {
    uint64_t image = 0;
    Use use = Use::Read;
    bool operator==(const ImageUse& o) const { return image == o.image && use == o.use; }
};

// What one command buffer's recording does to images, in record order.
struct CmdUses {
    std::vector<ImageUse> uses;
    bool unknownWrites = false;  // it has a command whose image writes the layer cannot see
    void clear() {
        uses.clear();
        unknownWrites = false;
    }
};

inline bool writes(Use u) { return u == Use::Write || u == Use::Modify; }

class ContentTracker {
public:
    struct Img {
        bool valid[2] = {true, true};  // the GPU's copy is current (a new image: undefined on both, so both)
        bool kept = false;             // its contents live across frames
        uint32_t localFrames = 0;      // frames whose first use of it was a discard or a full write
        int8_t first = -1;             // first use in the current frame (Use), -1: none yet
    };

    // The first image whose copy on `gpu` is out of date when these command
    // buffers run there in order (0: none). Nothing changes.
    uint64_t stale(uint32_t gpu, const std::vector<const CmdUses*>& cbs) const {
        std::unordered_map<uint64_t, bool> now;  // images this walk wrote
        for (const CmdUses* c : cbs) {
            if (!c) continue;
            for (const ImageUse& u : c->uses) {
                if (u.use == Use::Discard || u.use == Use::Write) {
                    now[u.image] = true;
                    continue;
                }
                auto w = now.find(u.image);
                if (w != now.end()) continue;  // written earlier in this walk
                if (!validOn(gpu, u.image)) return u.image;
                if (u.use == Use::Modify) now[u.image] = true;
            }
        }
        return 0;
    }

    // Whether these command buffers should also run on the other GPU.
    // `frameGpu`: the GPU the frame runs on.
    bool wantsBoth(uint32_t frameGpu, const std::vector<const CmdUses*>& cbs, bool warmup) const {
        if (warmup) return true;
        for (const CmdUses* c : cbs) {
            if (!c) continue;
            for (const ImageUse& u : c->uses) {
                if (!writes(u.use)) continue;
                auto it = imgs_.find(u.image);
                if (it == imgs_.end()) {
                    if (frameGpu == 1) return true;  // never seen: not known to be per-frame
                    continue;
                }
                if (it->second.kept) return true;
                if (frameGpu == 1 && it->second.localFrames == 0) return true;
            }
        }
        return false;
    }

    // These command buffers ran on the GPUs in `mask` (bit 0: GPU0, bit 1: GPU1).
    void ran(uint32_t mask, const std::vector<const CmdUses*>& cbs) {
        const bool on0 = mask & 1u, on1 = mask & 2u;
        for (const CmdUses* c : cbs) {
            if (!c) continue;
            for (const ImageUse& u : c->uses) {
                Img& i = imgs_[u.image];
                if (i.first < 0) i.first = static_cast<int8_t>(u.use);
                if (u.use != Use::Read) {
                    i.valid[0] = on0;
                    i.valid[1] = on1;
                }
            }
            if (c->unknownWrites && on0 != on1)
                for (auto& [h, i] : imgs_) {
                    if (!on0) i.valid[0] = false;
                    if (!on1) i.valid[1] = false;
                }
        }
    }

    // A present ended the frame: learn which images live across frames.
    void endFrame() {
        for (auto& [h, i] : imgs_) {
            if (i.first < 0) continue;
            const Use u = static_cast<Use>(i.first);
            if (u == Use::Read || u == Use::Modify)
                i.kept = true;
            else
                i.localFrames++;
            i.first = -1;
        }
    }

    void markKept(uint64_t image) { imgs_[image].kept = true; }
    void forget(uint64_t image) { imgs_.erase(image); }
    bool validOn(uint32_t gpu, uint64_t image) const {
        auto it = imgs_.find(image);
        return it == imgs_.end() || it->second.valid[gpu ? 1 : 0];
    }
    const Img* find(uint64_t image) const {
        auto it = imgs_.find(image);
        return it == imgs_.end() ? nullptr : &it->second;
    }
    uint64_t tracked() const { return imgs_.size(); }
    uint64_t keptCount() const {
        uint64_t n = 0;
        for (auto& [h, i] : imgs_) n += i.kept;
        return n;
    }
    // The same, for the keys `pick` accepts (the layer keys buffers apart from images).
    template <class P>
    uint64_t tracked(P pick) const {
        uint64_t n = 0;
        for (auto& [h, i] : imgs_) n += pick(h);
        return n;
    }
    template <class P>
    uint64_t keptCount(P pick) const {
        uint64_t n = 0;
        for (auto& [h, i] : imgs_) n += i.kept && pick(h);
        return n;
    }

private:
    std::unordered_map<uint64_t, Img> imgs_;
};

// The choice for one submit on the routed queue.
struct SubmitFacts {
    uint32_t target = 0;  // the alternate-frame rule's GPU for the current frame
    int8_t frameGpu = -1; // the frame's GPU so far (-1: this is its first submit)
    bool twinsOk = false; // every command buffer has a twin that recorded everything
    bool staleGpu1 = false;  // it reads an image whose GPU1 copy is out of date
    bool both = false;    // the contents rule wants it on both GPUs
    bool catchUpOk = true;  // the frame's earlier GPU1-only command buffers are unchanged
};

struct SubmitChoice {
    uint32_t mask = 1;     // GPUs it runs on (bit 0: GPU0, bit 1: GPU1)
    int8_t frameGpu = 0;   // the frame's GPU after this submit
    bool fallback = false; // a submit of a GPU1-rule frame that runs on GPU0's frame
    bool moved = false;    // the frame moves from GPU1 to GPU0 now (catch-up first)
    bool split = false;    // it had to move but cannot catch up
    bool held = false;     // GPU1 could run it, but its frame is GPU0's
};

inline SubmitChoice chooseSubmit(const SubmitFacts& f) {
    SubmitChoice c;
    const bool canGpu1 = f.twinsOk && !f.staleGpu1;
    const uint32_t want = f.frameGpu < 0 ? f.target : static_cast<uint32_t>(f.frameGpu);
    if (want == 1 && canGpu1) {
        c.mask = f.both ? 3u : 2u;
        c.frameGpu = 1;
        return c;
    }
    c.frameGpu = 0;
    c.mask = f.both && canGpu1 ? 3u : 1u;
    c.fallback = f.target == 1;
    if (want == 1 && f.frameGpu == 1) {  // a GPU1 frame that GPU1 cannot finish
        c.moved = f.catchUpOk;
        c.split = !f.catchUpOk;
        c.mask = 1;
    } else if (want == 0 && f.target == 1 && canGpu1) {
        c.held = true;
    }
    return c;
}

}  // namespace o2g::layer
