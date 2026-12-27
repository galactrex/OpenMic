#include "app/tune/tune.h"

#include "dsp/chain.h"
#include "dsp/eq.h"
#include "dsp/fft.h"
#include "dsp/presets.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <vector>

namespace om::tune {

using namespace om::dsp;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFloorDb = -120.0;
constexpr double kMaxSec = 60.0;
constexpr double kFrameSec = 0.010;  // the gate's own detector window

double powDb(double p) { return p > 1e-12 ? 10.0 * std::log10(p) : kFloorDb; }

float round1(double v) { return static_cast<float>(std::round(v * 10.0) / 10.0); }

double percentile(std::vector<double> v, double q) {
    if (v.empty()) return kFloorDb;
    const size_t i = std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i), v.end());
    return v[i];
}

struct Biquad2 {
    double b0, b1, b2, a1, a2, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    double run(double x) {
        const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

// The two K-weighting filters of BS.1770 from their analogue prototypes, so any sample rate works.
Biquad2 kShelf(double fs) {
    const double k = std::tan(kPi * 1681.974450955533 / fs), q = 0.7071752369554196;
    const double vh = std::pow(10.0, 3.999843853973347 / 20.0), vb = std::pow(vh, 0.4996667741545416);
    const double a0 = 1.0 + k / q + k * k;
    return {(vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
            2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
}
Biquad2 kHighPass(double fs) {
    const double k = std::tan(kPi * 38.13547087602444 / fs), q = 0.5003270373238773;
    const double a0 = 1.0 + k / q + k * k;
    return {1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
}

// One EQ band's job: where its effect is judged, and how far Auto may move it from the style.
struct Region {
    double lo, hi;
    double maxCut, maxBoost;
};
constexpr std::array<Region, 6> kRegions = {{
    {100, 180, 6, 2},     // Body: a high voice has little here, so boosts stay small
    {200, 330, 6, 2},     // Mud
    {800, 1400, 5, 2},    // Honk
    {2500, 4500, 2, 5},   // Presence: where crispness lives, so it is barely ever cut
    {5500, 8000, 5, 2},   // Edge: the de-esser does the rest
    {9000, 14000, 4, 6},  // Air
}};
constexpr double kStrength = 0.75;    // how much of a difference is corrected
constexpr double kDeadZoneDb = 1.0;   // voices differ this much and more; leave it
constexpr double kMinBandSnrDb = 12.0;
constexpr double kNoisySnrDb = 18.0;
constexpr double kMaxLimiterDb = 5.0;
constexpr double kBandSlackDb = 1.5;  // how far one band may go to make up for its neighbours
constexpr double kQuietDb = 6.0;      // this far under the target, the mic itself needs turning up

double centre(const Region& r) { return std::sqrt(r.lo * r.hi); }

// The recording split into 10 ms frames, each marked as speech, pause or neither.
struct Frames {
    size_t len = 0;
    std::vector<double> db;
    std::vector<char> speech, pause;
    double noiseDb = kFloorDb;    // the room between words
    double noiseTopDb = kFloorDb; // its loudest frames
    double speechDb = kFloorDb;   // mean power of the speech frames
    double softDb = kFloorDb;     // the quietest speech that must get through the gate
    double speechSec = 0.0;
};

Frames split(std::span<const float> x, double fs) {
    Frames f;
    f.len = std::max<size_t>(1, static_cast<size_t>(fs * kFrameSec));
    for (size_t i = 0; i + f.len <= x.size(); i += f.len) {
        double p = 0.0;
        for (size_t k = 0; k < f.len; ++k) p += double(x[i + k]) * x[i + k];
        f.db.push_back(powDb(p / double(f.len)));
    }
    if (f.db.empty()) return f;
    const double low = percentile(f.db, 0.08), top = percentile(f.db, 0.95);
    // Room noise alone, or silence, has no such spread between its quiet and its loud moments.
    if (top - low < 9.0 || top <= -100.0) return f;
    const double line = std::max(low + 8.0, top - 24.0);
    double sum = 0.0;
    size_t n = 0;
    std::vector<double> quiet, active;
    f.speech.resize(f.db.size());
    f.pause.resize(f.db.size());
    for (size_t i = 0; i < f.db.size(); ++i) {
        if (f.db[i] >= line) {
            f.speech[i] = 1;
            sum += std::pow(10.0, f.db[i] / 10.0);
            ++n;
            active.push_back(f.db[i]);
        } else if (f.db[i] <= low + 4.0) {
            f.pause[i] = 1;
            quiet.push_back(f.db[i]);
        }
    }
    f.speechSec = double(n) * kFrameSec;
    if (n == 0) return f;
    f.speechDb = powDb(sum / double(n));
    f.softDb = percentile(active, 0.10);
    f.noiseDb = percentile(quiet, 0.5);
    f.noiseTopDb = percentile(quiet, 0.98);
    return f;
}

bool clips(std::span<const float> x) {
    int runs = 0, run = 0;
    for (const float v : x) {
        run = std::fabs(v) >= 0.985f ? run + 1 : 0;
        if (run == 3) ++runs;
    }
    return runs >= 10;
}

// Mean power per bin over the frames marked in `use`.
std::vector<double> spectrum(std::span<const float> x, const Frames& f, const std::vector<char>& use, int size) {
    const size_t bins = static_cast<size_t>(size) / 2 + 1;
    std::vector<double> acc(bins, 0.0);
    std::vector<float> win(static_cast<size_t>(size)), in(win.size());
    for (size_t i = 0; i < win.size(); ++i) win[i] = float(0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / size));
    std::vector<std::complex<float>> out(bins);
    RealFft fft(size);
    size_t n = 0;
    for (size_t at = 0; at + win.size() <= x.size(); at += win.size() / 2) {
        const size_t mid = (at + win.size() / 2) / f.len;
        if (mid >= use.size() || !use[mid]) continue;
        for (size_t i = 0; i < in.size(); ++i) in[i] = x[at + i] * win[i];
        fft.forward(in.data(), out.data());
        for (size_t b = 0; b < bins; ++b) acc[b] += std::norm(out[b]);
        ++n;
    }
    if (n)
        for (double& v : acc) v /= double(n);
    return acc;
}

double bandPower(const std::vector<double>& spec, double fc, double fs, int size) {
    const double hz = fs / size, w = std::pow(2.0, 1.0 / 6.0);
    double p = 0.0;
    for (size_t b = 1; b < spec.size(); ++b)
        if (double(b) * hz >= fc / w && double(b) * hz < fc * w) p += spec[b];
    return p;
}

// How far the voice is from an even one, per region, and how far it stands above the room there.
struct Shape {
    std::array<double, 6> off{}, snr{};
};

Shape shapeOf(std::span<const float> x, const Frames& f, double fs) {
    int size = 512;
    while (size < fs * 0.04) size *= 2;
    const std::vector<double> voice = spectrum(x, f, f.speech, size), room = spectrum(x, f, f.pause, size);
    const auto read = [&](double lo, double hi, double& off, double& snr) {
        double d = 0.0, v = 0.0, r = 0.0;
        int n = 0;
        for (double fc = lo * std::pow(2.0, 1.0 / 6.0); fc < std::min(hi, fs * 0.45); fc *= std::pow(2.0, 1.0 / 3.0)) {
            const double pv = bandPower(voice, fc, fs, size), pr = bandPower(room, fc, fs, size);
            d += powDb(std::max(pv - pr, pv * 0.03)) - evenVoiceDb(fc);
            v += pv;
            r += pr;
            ++n;
        }
        off = n ? d / n : 0.0;
        snr = n ? powDb(v) - powDb(r) : 0.0;
    };
    Shape s;
    double level = 0.0, unused = 0.0;
    read(300, 3000, level, unused);
    for (size_t i = 0; i < kRegions.size(); ++i) {
        read(kRegions[i].lo, kRegions[i].hi, s.off[i], s.snr[i]);
        s.off[i] -= level;
    }
    return s;
}

// Whether a band still does its region's job: a voice somebody made can have it moved or switched off.
bool inPlace(const BandParams& b, const Region& r) {
    const bool shapes = b.type == BandType::Bell || b.type == BandType::LowShelf || b.type == BandType::HighShelf;
    return shapes && b.freqHz >= r.lo / 1.5 && b.freqHz <= r.hi * 1.5;
}

// The style's EQ with each region moved toward an even voice, solved on the real filters' curve
// because neighbouring bands overlap.
void fitEq(ChainParams& p, const Shape& s, double fs) {
    std::array<double, 6> goal{}, lo{}, hi{};
    for (size_t i = 0; i < 6; ++i) {
        const Region& r = kRegions[i];
        double move = -kStrength * (std::fabs(s.off[i]) <= kDeadZoneDb
                                        ? 0.0
                                        : s.off[i] - std::copysign(kDeadZoneDb, s.off[i]));
        move = std::clamp(move, -r.maxCut, r.maxBoost);
        const double before = EqStage::curveDb(p, centre(r), fs);
        double want = before + move;
        // Nothing but room there: lifting it, by the style or by Auto, only adds hiss. The further
        // below any voice it sits, the more likely the mic just stops short, with nothing to bring back.
        const double room = std::clamp((s.snr[i] - kMinBandSnrDb / 2.0) / (kMinBandSnrDb / 2.0), 0.0, 1.0);
        const double there = std::clamp((s.off[i] + 16.0) / 6.0, 0.0, 1.0);
        if (want > 0.0) want *= room * there;
        if (centre(r) >= fs * 0.45) want = 0.0;
        goal[i] = want;
        if (!inPlace(p.bands[i], r)) continue;
        const double band = p.bands[i].gainDb + want - before;
        lo[i] = band - kBandSlackDb;
        hi[i] = band + kBandSlackDb;
    }
    for (int pass = 0; pass < 24; ++pass)
        for (size_t i = 0; i < 6; ++i) {
            if (!inPlace(p.bands[i], kRegions[i])) continue;
            const double err = goal[i] - EqStage::curveDb(p, centre(kRegions[i]), fs);
            p.bands[i].gainDb = static_cast<float>(std::clamp(p.bands[i].gainDb + 0.6 * err, lo[i], hi[i]));
        }
    for (size_t i = 0; i < 6; ++i)
        if (inPlace(p.bands[i], kRegions[i])) p.bands[i].gainDb = round1(p.bands[i].gainDb);
}

using Signal = std::vector<double>;

// One stage over the whole signal, in place. Returns its gain reduction in the speech frames, in dB.
template <class Stage>
std::vector<double> runStage(Signal& x, const Frames& f, double fs, const ChainParams& p) {
    Stage stage;
    stage.prepare(fs, 1);
    stage.setParams(p);
    std::vector<double> gr;
    for (size_t i = 0; i < f.db.size(); ++i) {
        double* ch[1] = {x.data() + i * f.len};
        stage.process(ch, 1, int(f.len));
        if (f.speech[i]) gr.push_back(-stage.grDb());
    }
    return gr;
}

// What the de-esser is given: rumble cut, gate and EQ bands, in the chain's order.
Signal front(std::span<const float> x, const Frames& f, double fs, const ChainParams& p) {
    Signal y(x.begin(), x.end());
    EqStage eq;
    Gate gate;
    eq.prepare(fs, 1);
    gate.prepare(fs, 1);
    eq.setParams(p);
    eq.reset();
    gate.setParams(p);
    for (size_t i = 0; i < f.db.size(); ++i) {
        double* ch[1] = {y.data() + i * f.len};
        eq.processRumble(ch, 1, int(f.len));
        gate.process(ch, 1, int(f.len));
        eq.processBands(ch, 1, int(f.len));
    }
    return y;
}

// The recording through the real chain: how loud it ends up and how hard the limiter works.
struct Heard {
    double loudness = kFloorDb, limiterDb = 0.0;
};

Heard hear(std::span<const float> x, const Frames& f, double fs, const ChainParams& p) {
    Heard h;
    Chain c;
    if (!c.prepare(fs, 1, int(f.len))) return h;
    c.setParams(p);
    std::vector<float> out(x.size());
    std::vector<double> lim;
    for (size_t i = 0; i < f.db.size(); ++i) {
        c.process(x.data() + i * f.len, out.data() + i * f.len, int(f.len));
        if (f.speech[i]) lim.push_back(-c.taps().limGrDb);
    }
    h.loudness = loudness(out, fs);
    h.limiterDb = percentile(lim, 0.99);
    return h;
}

double mean(const std::vector<double>& v) {
    double s = 0.0;
    for (const double d : v) s += d;
    return v.empty() ? 0.0 : s / double(v.size());
}

// Where the "s" sounds sit and how loud they are against the voice, after the EQ.
struct Sibilance {
    double freqHz = 0, overDb = kFloorDb;
};

Sibilance sibilance(const Signal& eqd, const Frames& f, double fs) {
    int size = 256;
    while (size < fs * 0.01) size *= 2;
    const size_t bins = static_cast<size_t>(size) / 2 + 1;
    const double hz = fs / size;
    std::vector<float> in(static_cast<size_t>(size));
    std::vector<std::complex<float>> out(bins);
    RealFft fft(size);
    std::vector<double> high, all;
    double num = 0.0, den = 0.0;
    for (size_t i = 0; i < f.db.size(); ++i) {
        if (!f.speech[i] || i * f.len + in.size() > eqd.size()) continue;
        for (size_t k = 0; k < in.size(); ++k)
            in[k] = float(eqd[i * f.len + k] * (0.5 - 0.5 * std::cos(2.0 * kPi * double(k) / size)));
        fft.forward(in.data(), out.data());
        double hi = 0.0, tot = 0.0, m = 0.0;
        for (size_t b = 1; b < bins; ++b) {
            const double p = std::norm(out[b]), hzb = double(b) * hz;
            tot += p;
            if (hzb >= 4500.0 && hzb <= 12000.0) {
                hi += p;
                m += p * hzb;
            }
        }
        high.push_back(powDb(hi));
        all.push_back(tot);
        if (hi > 0.5 * tot) {
            num += m;
            den += hi;
        }
    }
    Sibilance s;
    if (high.empty()) return s;
    s.overDb = percentile(high, 0.97) - powDb(mean(all));
    if (den > 0.0) s.freqHz = num / den;
    return s;
}

// Moves one threshold until `read` of the result reaches target; more reduction the lower it is.
template <class Read>
void bisect(float& thresh, double lo, double hi, double target, Read&& read) {
    for (int i = 0; i < 9; ++i) {
        const double mid = 0.5 * (lo + hi);
        thresh = static_cast<float>(mid);
        (read() > target ? lo : hi) = mid;
    }
    thresh = static_cast<float>(std::round(5.0 * (lo + hi)) / 10.0);
}

}  // namespace

double evenVoiceDb(double fHz) {
    // Thirds of an octave from 63 Hz: an average speaking voice, recalled from the published
    // long-term average speech spectrum (Byrne et al. 1994) and not checked against the paper. It is
    // a starting point for listening, not a standard.
    static constexpr double kDb[] = {38.6, 43.5, 54.4, 57.7, 56.8, 60.2, 60.3, 59.0, 62.1, 62.1, 60.5, 56.8, 53.7,
                                     53.0, 52.0, 48.7, 48.1, 46.8, 45.6, 44.5, 44.3, 43.7, 43.4, 41.3, 40.7};
    constexpr int kN = int(std::size(kDb));
    const double at = std::clamp(3.0 * std::log2(std::max(fHz, 1.0) / 63.0), 0.0, double(kN - 1));
    const int i = std::min(int(at), kN - 2);
    return kDb[i] + (at - i) * (kDb[i + 1] - kDb[i]);
}

double loudness(std::span<const float> mono, double fs) {
    Biquad2 a = kShelf(fs), b = kHighPass(fs);
    const size_t hop = static_cast<size_t>(fs * 0.1);
    if (hop == 0) return kFloorDb;
    std::vector<double> hops;
    double p = 0.0;
    size_t n = 0;
    for (const float v : mono) {
        const double y = b.run(a.run(v));
        p += y * y;
        if (++n == hop) {
            hops.push_back(p / double(hop));
            p = 0.0;
            n = 0;
        }
    }
    std::vector<double> blocks;  // 400 ms, 75 % overlap
    for (size_t i = 0; i + 4 <= hops.size(); ++i) blocks.push_back((hops[i] + hops[i + 1] + hops[i + 2] + hops[i + 3]) / 4.0);
    const auto gated = [&](double gateLufs) {
        double s = 0.0;
        size_t k = 0;
        for (const double v : blocks)
            if (-0.691 + powDb(v) > gateLufs) {
                s += v;
                ++k;
            }
        return k ? -0.691 + powDb(s / double(k)) : kFloorDb;
    };
    const double first = gated(-70.0);
    return first <= kFloorDb ? kFloorDb : gated(first - 10.0);
}

Result tune(std::span<const float> mono, double fs, const ChainParams& style) {
    Result r;
    r.params = style;
    if (!(fs >= 16000.0 && fs <= 192000.0)) return r;
    mono = mono.first(std::min(mono.size(), static_cast<size_t>(fs * kMaxSec)));
    if (clips(mono)) {
        r.verdict = Verdict::Clipping;
        return r;
    }

    ChainParams p = clamp(style);
    p.enabled = true;
    // A style with no processing of its own (Flat) still gets an even, controlled voice.
    if (p.compRatio <= 1.0f || p.gateRangeDb >= 0.0f) {
        const ChainParams b = preset(Voice::Broadcast);
        p.rumbleHz = std::max(p.rumbleHz, b.rumbleHz);
        p.rumbleSlope = b.rumbleSlope;
        p.gateRangeDb = b.gateRangeDb;
        p.compRatio = b.compRatio;
        p.compAttackMs = b.compAttackMs;
        p.compReleaseMs = b.compReleaseMs;
    }
    p.limCeilingDb = std::min(p.limCeilingDb, -1.0f);

    // Speech and room are told apart behind the rumble cut, where the gate listens.
    std::vector<float> x(mono.size());
    {
        ChainParams bare = preset(Voice::Flat);
        bare.rumbleHz = p.rumbleHz;
        bare.rumbleSlope = p.rumbleSlope;
        Chain c;
        if (!c.prepare(fs, 1, 4096)) return r;
        c.setParams(bare);
        c.process(mono.data(), x.data(), int(mono.size()));
    }
    const Frames f = split(x, fs);
    r.speechDb = float(f.speechDb);
    r.noiseDb = float(f.noiseDb);
    if (f.speechSec < kMinSpeechSec) return r;
    if (f.speechDb < -62.0) {
        r.verdict = Verdict::TooQuiet;
        return r;
    }
    r.loudnessBefore = float(loudness(mono, fs));
    const double snr = f.speechDb - f.noiseDb;

    // The spectrum is read from the raw mic: the rumble cut is part of the style, not of the voice.
    fitEq(p, shapeOf(mono, f, fs), fs);

    // The gate needs the room a full range below its threshold to close all the way, and must sit
    // above the loudest the room gets, but never inside soft speech.
    const double full = std::min(f.noiseDb - double(p.gateRangeDb), f.softDb - 6.0);
    p.gateThreshDb = round1(std::clamp(std::min(std::max(full, f.noiseTopDb + 5.0), f.softDb - 1.0), -80.0, -20.0));
    if (snr < kNoisySnrDb) p.gateRangeDb = std::max(p.gateRangeDb, -12.0f);  // a deep gate on loud noise pumps

    // De-esser: how sharp the "s" sounds are after the EQ sets how much they are pulled down.
    Signal voice = front(mono, f, fs, p);
    const Sibilance s = sibilance(voice, f, fs);
    if (s.freqHz > 0.0) p.essFreqHz = float(std::round(std::clamp(s.freqHz * 0.75, 4500.0, 8000.0) / 100.0) * 100.0);
    const double essTarget = std::clamp(3.0 + 0.5 * (s.overDb + 6.0), 0.5, 7.0);
    bisect(p.essThreshDb, -60.0, 0.0, essTarget, [&] {
        Signal t = voice;
        return percentile(runStage<DeEsser>(t, f, fs, p), 0.97);
    });
    runStage<DeEsser>(voice, f, fs, p);

    // Compressor, then loudness on the finished sound. A quiet mic can run out of output gain: then
    // lighter compression, which costs less level, gets the voice closer.
    Heard h;
    for (const double compDb : {std::clamp(1.5 + double(p.compRatio) * 0.8, 2.0, 5.5), 2.0}) {
        bisect(p.compThreshDb, -60.0, 0.0, compDb, [&] {
            Signal t = voice;
            return mean(runStage<Compressor>(t, f, fs, p));
        });
        p.outGainDb = 0.0f;
        for (int pass = 0; pass < 6; ++pass) {
            h = hear(mono, f, fs, p);
            double step = kTargetLoudness - h.loudness;
            // Loudness is not worth a squashed voice.
            const double over = h.limiterDb - kMaxLimiterDb;
            if (over > 0.0) step = std::min(step, -0.5 * over);
            const float next = round1(std::clamp(p.outGainDb + step, -12.0, 12.0));
            if (std::fabs(next - p.outGainDb) < 0.15f) break;
            p.outGainDb = next;
        }
        if (p.outGainDb < 12.0f || h.loudness > kTargetLoudness - 0.5) break;
    }
    r.loudnessAfter = float(hear(mono, f, fs, p).loudness);
    r.params = clamp(p);
    r.params.enabled = style.enabled;
    r.verdict = snr < kNoisySnrDb                                 ? Verdict::Noisy
                : r.loudnessAfter < kTargetLoudness - kQuietDb ? Verdict::Quiet
                                                                  : Verdict::Good;
    return r;
}

}  // namespace om::tune
