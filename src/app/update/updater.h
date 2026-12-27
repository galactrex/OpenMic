#pragma once
// Finding and fetching a new OpenMic. Two plain requests to GitHub: the signed release text once a
// day, and OpenMic.exe when the person asks for it. Both run on a worker thread; the window polls.
//
// The new exe is written to a folder of its own under the person's temp folder, read back and
// checked against the signed release, and held open so that nobody can write, rename or replace it
// (nor rename a folder above it) until it runs. It then installs itself: OpenMic.exe --update.
#include "app/update/release.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace om::update {

enum class Fetched { Ok, NotFound, Failed };
// GETs https://github.com<path>, following GitHub's redirects, into out: Failed when there is no
// answer or more than maxBytes come back.
using Fetch = std::function<Fetched(const std::wstring& path, std::size_t maxBytes, std::vector<std::uint8_t>& out)>;
Fetched fetchFromGitHub(const std::wstring& path, std::size_t maxBytes, std::vector<std::uint8_t>& out);

std::wstring releaseTextPath();             // of GitHub's latest release, which is never a pre-release
std::wstring exePath(const Version&);       // OpenMic.exe of that version's release

enum class Check { Found, UpToDate, Failed };
// NotFound counts as up to date: the latest release was made before OpenMic could update itself.
Check checkForUpdate(const Fetch&, const PublicKey&, const Version& current, Release& out);

// An exe on disk that is proven and cannot change while this object lives.
struct StagedExe {
    std::wstring path;
    std::unique_ptr<void, decltype(&CloseHandle)> hold{nullptr, &CloseHandle};
};

enum class Download { Ok, Failed, NotOurs, Disk };
Download downloadUpdate(const Fetch&, const Release&, const std::wstring& dir, StagedExe& out);
// The disk half of it, for a dir that does not exist yet (its parent does).
Download stageExe(const Release&, std::span<const std::uint8_t> bytes, const std::wstring& dir, StagedExe& out);

// The staging folder, and removing it: only OpenMic.exe and the then empty folder are deleted.
std::wstring stagingDir();
void clearStaging(const std::wstring& dir);

// Starts the staged exe with --update as the person, not as administrator. Null: see GetLastError.
HANDLE startStaged(const StagedExe&);

// One check or download at a time on a thread of its own. A thread that is still running when the
// app quits ends with it.
class Worker {
public:
    struct Result {
        bool wasCheck = false;
        Check check = Check::Failed;
        Release release;
        Download download = Download::Failed;
        StagedExe exe;
    };
    explicit Worker(Fetch fetch) : fetch_(std::move(fetch)), box_(std::make_shared<Box>()) {}
    bool busy() const { return busy_; }
    void check(const PublicKey&, const Version& current);
    void download(const Release&, const std::wstring& dir);
    std::optional<Result> poll();  // the finished work, once

private:
    struct Box {
        std::mutex m;
        std::optional<Result> done;
    };
    void run(bool isCheck, std::function<void(Result&)> work);

    Fetch fetch_;
    std::shared_ptr<Box> box_;
    bool busy_ = false;
};

}  // namespace om::update
