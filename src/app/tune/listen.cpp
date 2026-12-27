#include "app/tune/listen.h"

#include "dsp/chain.h"

#include <algorithm>
#include <cmath>

namespace om::tune {

namespace {

constexpr double kGapSec = 0.25;   // shorter than this between two words is still talking
constexpr double kMostSec = 5.5;   // of kReadSec: a fast reader is done here
constexpr double kLongSec = 10.0;  // talked this long without a pause: enough
constexpr float kSilentDb = -120.f;

float percentile(std::vector<float> v, double p) {
    const size_t at = std::min(v.size() - 1, size_t(p * double(v.size())));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(at), v.end());
    return v[at];
}

// The level a block has to pass to count as a voice: clear of the room, near the loud blocks.
float talkLevel(const std::vector<float>& db) {
    return std::max({-60.f, percentile(db, 0.10) + 9.f, percentile(db, 0.95) - 28.f});
}

float blockDb(double sum, size_t n) { return sum > 0 ? float(10.0 * std::log10(sum / double(n))) : kSilentDb; }

}  // namespace

void Listener::start(double fs, int channels) {
    *this = {};
    fs_ = fs;
    blockFrames_ = std::max<size_t>(1, size_t(std::lround(kBlockSec * fs)));
    barFrames_ = std::max<size_t>(1, size_t(std::lround(kBarSec * fs)));
    const size_t n = size_t(std::max(1, channels));
    ch_.resize(n);
    levels_.resize(n);
    sum_.assign(n, 0.0);
}

void Listener::push(std::span<const float> x) {
    if (!started()) return;
    const size_t n = ch_.size();
    for (size_t at = 0; at + n <= x.size() && state_ == State::Listening; at += n) {
        for (size_t c = 0; c < n; ++c) {
            const float v = std::isfinite(x[at + c]) ? x[at + c] : 0.f;
            ch_[c].push_back(v);
            sum_[c] += double(v) * v;
            barPeak_ = std::max(barPeak_, std::fabs(v));
        }
        ++frames_;
        if (++inBar_ == barFrames_) {
            bars_.push_back(std::min(1.f, barPeak_));
            barPeak_ = 0;
            inBar_ = 0;
        }
        if (++inBlock_ == blockFrames_) {
            for (size_t c = 0; c < n; ++c) {
                levels_[c].push_back(blockDb(sum_[c], blockFrames_));
                sum_[c] = 0;
            }
            inBlock_ = 0;
            judge();
        }
    }
}

size_t Listener::loudest() const {
    size_t best = 0;
    float most = -1e9f;
    for (size_t c = 0; c < levels_.size(); ++c) {
        if (levels_[c].empty()) continue;
        if (const float db = percentile(levels_[c], 0.95); db > most) most = db, best = c;
    }
    return best;
}

void Listener::judge() {
    const std::vector<float>& db = levels_[loudest()];
    const float talk = talkLevel(db);
    const size_t gap = size_t(kGapSec / kBlockSec);
    size_t blocks = 0, last = 0;  // last: one past the latest block with a voice in it
    for (size_t i = 0; i < db.size(); ++i) {
        if (db[i] <= talk) continue;
        blocks += last && i - last <= gap ? i - last + 1 : 1;
        last = i + 1;
    }
    talking_ = double(blocks) * kBlockSec;
    // Single blocks of a fan or a click pass now and then; half a second of them is a voice.
    if (talking_ >= 0.5) progress_ = std::max(progress_, std::min(1.f, float(talking_ / kReadSec)));
    const double paused = double(db.size() - last) * kBlockSec, all = seconds();
    if ((talking_ >= kMostSec && paused >= kPauseSec) || talking_ >= kLongSec || (all >= kMaxSec && talking_ >= 1.0)) {
        state_ = State::Heard;
        progress_ = 1.f;
    } else if (all >= kMaxSec || (all >= kNothingSec && talking_ < 1.0)) {
        state_ = State::Nothing;
    }
}

std::vector<float> Listener::voice() const { return ch_.empty() ? std::vector<float>{} : ch_[loudest()]; }

Take makeTake(std::span<const float> mono, double fs, const dsp::ChainParams& style) {
    Take t;
    t.fs = fs;
    t.result = tune(mono, fs, style);
    if (!tuned(t.result.verdict) || mono.empty()) return t;

    // From the first word to the last, with a breath around them.
    const size_t block = std::max<size_t>(1, size_t(kGapSec * 0.1 * fs)), breath = size_t(0.25 * fs);
    std::vector<float> db;
    for (size_t at = 0; at + block <= mono.size(); at += block) {
        double sum = 0;
        for (size_t i = at; i < at + block; ++i) sum += double(mono[i]) * mono[i];
        db.push_back(blockDb(sum, block));
    }
    size_t from = 0, to = mono.size();
    if (!db.empty()) {
        const float talk = talkLevel(db);
        const auto loud = [&](float v) { return v > talk; };
        const auto first = std::find_if(db.begin(), db.end(), loud);
        if (first != db.end()) {
            const auto last = std::find_if(db.rbegin(), db.rend(), loud);
            const size_t a = size_t(first - db.begin()) * block, b = size_t(db.rend() - last) * block;
            from = a > breath ? a - breath : 0;
            to = std::min(mono.size(), b + breath);
        }
    }

    dsp::ChainParams on = t.result.params;
    on.enabled = true;
    dsp::Chain chain;
    constexpr int kChunk = 480;
    if (!chain.prepare(fs, 1, kChunk)) return t;
    chain.setParams(on);
    const size_t late = size_t(std::max(0, chain.latencyFrames()));
    std::vector<float> x(mono.begin(), mono.end());
    x.resize(x.size() + late, 0.f);
    for (size_t at = 0; at < x.size(); at += kChunk)
        chain.process(x.data() + at, x.data() + at, int(std::min<size_t>(kChunk, x.size() - at)));
    t.before.assign(mono.begin() + std::ptrdiff_t(from), mono.begin() + std::ptrdiff_t(to));
    t.after.assign(x.begin() + std::ptrdiff_t(from + late), x.begin() + std::ptrdiff_t(to + late));
    return t;
}

std::vector<float> peaks(std::span<const float> mono, size_t n) {
    std::vector<float> out(n, 0.f);
    for (size_t i = 0; i < n; ++i)
        for (size_t at = mono.size() * i / n; at < mono.size() * (i + 1) / n; ++at)
            out[i] = std::max(out[i], std::min(1.f, std::fabs(mono[at])));
    return out;
}

}  // namespace om::tune
