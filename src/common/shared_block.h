#pragma once
// The per-mic shared-memory block between the app and the APO, and the lock-free helpers that
// move data through it. Both sides are built by this repo with one compiler for x64, but the
// layout is still pinned by static_asserts so an accidental field change fails the build
// instead of silently desynchronising two processes. Bump kLayoutVersion when it changes.
#include "dsp/meters.h"
#include "dsp/params.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace om::common {

constexpr uint32_t kMagic = 'OMIC', kLayoutVersion = 1, kRingFrames = 1 << 15;  // ~0.68 s at 48k
// ringPush publishes ringWrite at least every kRingPushFrames frames, so a reader knows how far
// a push in flight can reach past the ringWrite it loaded (see the app's Link::readRing).
constexpr uint32_t kRingPushFrames = 8192;

struct SharedBlock {
    uint32_t magic, layoutVersion, size;
    uint32_t reserved0;  // aligns paramSeq; named so the block has no implicit padding
    // app -> APO
    std::atomic<uint64_t> paramSeq;  // seqlock: odd while writing
    dsp::ChainParams params;
    std::atomic<uint32_t> abBypass;  // momentary B (D3); not saved
    // APO -> APO: an LFX instance stamps (uint32 GetTickCount64) | 1 at lock and every block; 0 =
    // never. The SFX runs the chain only while no LFX stamp is fresh. It sits where padding before
    // appHeartbeat was, so the layout does not move.
    std::atomic<uint32_t> lfxSeen;
    std::atomic<uint64_t> appHeartbeat;  // app writes GetTickCount64 every second
    // APO -> app
    std::atomic<uint64_t> ownerToken;  // instance that writes meters/ring (see Task 11)
    std::atomic<uint64_t> ownerBeat;   // owner's block counter
    std::atomic<uint64_t> meterSeq;
    dsp::MeterTaps taps;
    uint32_t sampleRate, channels, latencyFrames;
    std::atomic<uint32_t> chainFailed;  // 1 = vendor APO could not be chained (Task 13)
    std::atomic<uint64_t> ringWrite;    // total frames written (monotonic)
    float ring[kRingFrames];            // mono post-chain (channel mean)
};

// Two processes map this block, so an atomic that fell back to a hidden lock would be a lock
// living in one process's memory only.
static_assert(std::atomic<uint32_t>::is_always_lock_free);
static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t));
static_assert(sizeof(std::atomic<uint64_t>) == sizeof(uint64_t));
static_assert(std::is_standard_layout_v<SharedBlock>);
static_assert(std::is_trivially_copyable_v<dsp::MeterTaps>);
static_assert(offsetof(SharedBlock, paramSeq) == 16);
static_assert(offsetof(SharedBlock, params) == 24);
static_assert(offsetof(SharedBlock, appHeartbeat) == 344);
static_assert(offsetof(SharedBlock, taps) == 376);
static_assert(offsetof(SharedBlock, ringWrite) == 424);
static_assert(offsetof(SharedBlock, ring) == 432);
static_assert(sizeof(SharedBlock) == 432 + sizeof(float) * kRingFrames);

// Seqlock over SharedBlock::params. One writer (the app), any number of readers (APO instances).
//
// The payload is copied with plain memcpy while the other side may be touching it. That is a
// data race in the letter of the C++ memory model, and it is benign by construction: the reader
// only keeps its copy when paramSeq was even and unchanged across the copy, which (with the
// fences below) proves no write overlapped it; any copy that might be torn is thrown away
// without its bytes being interpreted. ChainParams is trivially copyable with no implicit
// padding, so a byte copy is a full value copy. On x64 the fences cost nothing at run time;
// they stop the compiler from moving the copy across the sequence loads and stores.

// App side. Returns false and writes nothing when paramSeq is odd: either a writer died mid-copy
// (call recoverIfStuck first) or another writer is active, and finishing its sequence would
// publish its half-written bytes.
inline bool writeParams(SharedBlock& b, const dsp::ChainParams& p) {
    uint64_t seq = b.paramSeq.load(std::memory_order_relaxed);
    if ((seq & 1u) != 0) return false;
    if (!b.paramSeq.compare_exchange_strong(seq, seq + 1, std::memory_order_release, std::memory_order_relaxed))
        return false;
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(&b.params, &p, sizeof(dsp::ChainParams));
    std::atomic_thread_fence(std::memory_order_release);
    b.paramSeq.store(seq + 2, std::memory_order_release);
    return true;
}

// APO side, real-time safe: exactly one attempt, never spins, never blocks. On false, out keeps
// whatever the caller had (its last good parameters); a torn copy never reaches it. On true, seq
// is the paramSeq the copy was validated against, so a caller that remembers it knows exactly
// which write it holds.
inline bool tryReadParams(const SharedBlock& b, dsp::ChainParams& out, uint64_t& seq) {
    const uint64_t before = b.paramSeq.load(std::memory_order_acquire);
    if ((before & 1u) != 0) return false;
    dsp::ChainParams copy;
    std::memcpy(&copy, &b.params, sizeof(dsp::ChainParams));
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.paramSeq.load(std::memory_order_relaxed) != before) return false;
    out = copy;
    seq = before;
    return true;
}

inline bool tryReadParams(const SharedBlock& b, dsp::ChainParams& out) {
    uint64_t seq = 0;
    return tryReadParams(b, out, seq);
}

// App start: a previous app instance killed mid-write leaves paramSeq odd, which makes every
// read and write fail. Making it even again unblocks both; the payload may still be the dead
// writer's half-copy, so the caller writes its current parameters straight after. Even a torn
// payload is safe to run in the meantime because every DSP stage clamps what it is given.
inline void recoverIfStuck(SharedBlock& b) {
    uint64_t seq = b.paramSeq.load(std::memory_order_acquire);
    if ((seq & 1u) != 0)
        b.paramSeq.compare_exchange_strong(seq, seq + 1, std::memory_order_release, std::memory_order_relaxed);
}

// APO side, owner only (Task 11): appends mono frames, keeping the newest kRingFrames. Frame k of
// the stream lives at ring[k % kRingFrames]; ringWrite is published after the samples, so a
// reader that loads it with acquire sees every frame below it that has not been overwritten since.
// A block larger than kRingPushFrames is published in pieces of at most that size.
inline void ringPush(SharedBlock& b, const float* mono, uint32_t frames) {
    if (frames == 0) return;
    const uint64_t total = b.ringWrite.load(std::memory_order_acquire);
    // Frames older than the newest kRingFrames would be overwritten within this same push.
    const uint32_t skip = frames > kRingFrames ? frames - kRingFrames : 0;
    uint64_t pos = total + skip;
    uint32_t left = frames - skip;
    const float* src = mono + skip;
    while (left > 0) {
        const auto at = static_cast<uint32_t>(pos % kRingFrames);
        const uint32_t n = std::min({left, kRingFrames - at, kRingPushFrames});
        std::memcpy(&b.ring[at], src, n * sizeof(float));
        pos += n;
        src += n;
        left -= n;
        // The skipped frames count as written once the first piece lands.
        b.ringWrite.store(pos, std::memory_order_release);
    }
}

}  // namespace om::common
