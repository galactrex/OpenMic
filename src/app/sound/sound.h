#pragma once
// Auto's recording, the window's mic hold (app/ui/hold.h) and Auto's playback through WASAPI, in
// shared mode so nobody else loses the device.
// Each runs on a thread of its own; every call here returns at once except stop, which waits for
// that thread (a few milliseconds). Samples live in memory only.
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace om::sound {

class Recorder {
public:
    ~Recorder() { stop(); }
    // keep = false: the mic is only kept open (so OpenMic's filter runs); what comes in is dropped.
    void start(const std::wstring& endpointGuid, bool keep = true);
    void stop();
    bool failed() const { return failed_; }
    // Appends what came in since the last call, interleaved. The format stays 0 until the mic is
    // open. False: the mic could not be opened, or went away.
    bool read(std::vector<float>& out, double& fs, int& channels);

private:
    void run(std::wstring guid);

    std::thread thread_;
    std::atomic<bool> quit_{false}, failed_{false};
    bool keep_ = true;  // set before the thread starts
    std::mutex mutex_;
    std::vector<float> in_;
    double fs_ = 0;
    int channels_ = 0;
};

// Plays a mono clip on the default output, in both ears.
class Player {
public:
    ~Player() { stop(); }
    void play(std::shared_ptr<const std::vector<float>> clip, double fs, size_t from);
    void stop();
    // The sample being heard, or -1 once the clip is over or cannot be played.
    long long position() const { return at_.load(); }

private:
    void run(std::shared_ptr<const std::vector<float>> clip, double fs, size_t from);

    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<long long> at_{-1};
};

}  // namespace om::sound
