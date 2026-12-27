#include "app/update/updater.h"

#include <winhttp.h>

#include <system_error>
#include <thread>

namespace om::update {

namespace {

constexpr wchar_t kHost[] = L"github.com";
constexpr wchar_t kReleases[] = L"/galactrex/OpenMic/releases/";
constexpr wchar_t kExeName[] = L"\\OpenMic.exe";
// Per step of a request, and for a whole one: a server that drips bytes cannot hold it open forever.
constexpr int kStepMs = 15000;
constexpr ULONGLONG kWholeMs = 5 * 60 * 1000;

struct InternetCloser {
    void operator()(void* h) const { WinHttpCloseHandle(h); }
};
using Internet = std::unique_ptr<void, InternetCloser>;

bool readBack(HANDLE f, std::size_t size, std::vector<std::uint8_t>& out) {
    out.resize(size + 1);  // one more, so a longer file shows
    std::size_t have = 0;
    while (have < out.size()) {
        DWORD n = 0;
        if (!ReadFile(f, out.data() + have, DWORD(out.size() - have), &n, nullptr)) return false;
        if (n == 0) break;
        have += n;
    }
    out.resize(have);
    return true;
}

// The path the handle really leads to, without links on the way.
std::wstring finalPath(HANDLE f) {
    std::wstring p(1024, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(f, p.data(), DWORD(p.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n == 0 || n >= p.size()) return {};
    p.resize(n);
    return p.starts_with(L"\\\\?\\") && !p.starts_with(L"\\\\?\\UNC\\") ? p.substr(4) : p;
}

}  // namespace

Fetched fetchFromGitHub(const std::wstring& path, std::size_t maxBytes, std::vector<std::uint8_t>& out) {
    const ULONGLONG end = GetTickCount64() + kWholeMs;
    // The user agent says OpenMic and nothing about this PC or its version.
    const Internet session(WinHttpOpen(L"OpenMic", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), kStepMs, kStepMs, kStepMs, kStepMs)) return Fetched::Failed;
    const Internet connection(WinHttpConnect(session.get(), kHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return Fetched::Failed;
    // WinHTTP follows redirects by default, but never from https to http.
    const Internet request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return Fetched::Failed;
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        return Fetched::Failed;
    DWORD status = 0, size = sizeof status;
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &size, WINHTTP_NO_HEADER_INDEX))
        return Fetched::Failed;
    if (status == HTTP_STATUS_NOT_FOUND) return Fetched::NotFound;
    if (status != HTTP_STATUS_OK) return Fetched::Failed;

    std::vector<std::uint8_t> body, chunk(64 * 1024);
    for (;;) {
        DWORD n = 0;
        if (GetTickCount64() > end || !WinHttpReadData(request.get(), chunk.data(), DWORD(chunk.size()), &n))
            return Fetched::Failed;
        if (n == 0) break;
        if (body.size() + n > maxBytes) return Fetched::Failed;
        body.insert(body.end(), chunk.begin(), chunk.begin() + n);
    }
    out = std::move(body);
    return Fetched::Ok;
}

std::wstring releaseTextPath() { return std::wstring(kReleases) + L"latest/download/openmic-update.txt"; }

std::wstring exePath(const Version& v) {
    const std::string text = versionText(v);
    return std::wstring(kReleases) + L"download/v" + std::wstring(text.begin(), text.end()) + L"/OpenMic.exe";
}

Check checkForUpdate(const Fetch& fetch, const PublicKey& key, const Version& current, Release& out) {
    std::vector<std::uint8_t> body;
    switch (fetch(releaseTextPath(), kMaxTextBytes, body)) {
    case Fetched::NotFound: return Check::UpToDate;
    case Fetched::Failed: return Check::Failed;
    case Fetched::Ok: break;
    }
    Release r;
    if (!readRelease({reinterpret_cast<const char*>(body.data()), body.size()}, key, r)) return Check::Failed;
    if (r.version <= current) return Check::UpToDate;
    out = r;
    return Check::Found;
}

Download downloadUpdate(const Fetch& fetch, const Release& release, const std::wstring& dir, StagedExe& out) {
    std::vector<std::uint8_t> bytes;
    if (fetch(exePath(release.version), release.size, bytes) != Fetched::Ok) return Download::Failed;
    return stageExe(release, bytes, dir, out);
}

Download stageExe(const Release& release, std::span<const std::uint8_t> bytes, const std::wstring& dir, StagedExe& out) {
    if (!isExeOf(release, bytes)) return Download::NotOurs;
    // A new, empty folder every time: nothing that was already there can end up beside the exe.
    clearStaging(dir);
    if (dir.empty() || !CreateDirectoryW(dir.c_str(), nullptr)) return Download::Disk;
    const std::wstring path = dir + kExeName;
    const HANDLE w = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD n = 0;
    const bool written = w != INVALID_HANDLE_VALUE && WriteFile(w, bytes.data(), DWORD(bytes.size()), &n, nullptr) &&
                         n == bytes.size();
    if (w != INVALID_HANDLE_VALUE) CloseHandle(w);
    StagedExe staged;
    if (written) {
        // Windows runs no file that is open for writing, so it is opened again, for reading only and
        // sharing nothing else. A virus scanner may hold the new file for a moment.
        for (int i = 0; i < 20 && !staged.hold; ++i) {
            const HANDLE r = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (r != INVALID_HANDLE_VALUE)
                staged.hold.reset(r);
            else if (GetLastError() == ERROR_SHARING_VIOLATION)
                Sleep(100);
            else
                break;
        }
    }
    // What counts is the file as held now, not what was written to it.
    std::vector<std::uint8_t> held;
    Download result = Download::Disk;
    if (staged.hold && readBack(staged.hold.get(), release.size, held)) {
        staged.path = finalPath(staged.hold.get());
        result = !isExeOf(release, held) ? Download::NotOurs : staged.path.empty() ? Download::Disk : Download::Ok;
    }
    if (result == Download::Ok) {
        out = std::move(staged);
    } else {
        staged.hold.reset();
        clearStaging(dir);
    }
    return result;
}

std::wstring stagingDir() {
    wchar_t tmp[MAX_PATH + 1] = {};
    const DWORD n = GetTempPathW(MAX_PATH + 1, tmp);
    return n > 0 && n <= MAX_PATH ? std::wstring(tmp, n) + L"Galactrex.OpenMic.Update" : std::wstring();
}

void clearStaging(const std::wstring& dir) {
    if (dir.empty()) return;
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    // A link in the folder's place is removed itself; what it points to is left alone.
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) DeleteFileW((dir + kExeName).c_str());
    RemoveDirectoryW(dir.c_str());
}

HANDLE startStaged(const StagedExe& exe) {
    wchar_t system[MAX_PATH + 1] = {};
    const UINT n = GetSystemDirectoryW(system, MAX_PATH + 1);  // so the child does not keep its own folder in use
    if (n == 0 || n > MAX_PATH) return nullptr;
    std::wstring cmd = L"\"" + exe.path + L"\" --update";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.path.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, system, &si, &pi)) return nullptr;
    AllowSetForegroundWindow(pi.dwProcessId);  // so its administrator prompt comes up in front
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

void Worker::run(bool isCheck, std::function<void(Result&)> work) {
    busy_ = true;
    auto body = [box = box_, isCheck, work = std::move(work)] {
        Result r;
        try {
            work(r);
        } catch (const std::exception&) {
            r = {};  // out of memory: Failed
        }
        r.wasCheck = isCheck;
        const std::lock_guard lock(box->m);
        box->done = std::move(r);
    };
    try {
        std::thread(std::move(body)).detach();
    } catch (const std::system_error&) {
        // Windows gave no thread: the work failed.
        const std::lock_guard lock(box_->m);
        box_->done.emplace().wasCheck = isCheck;
    }
}

void Worker::check(const PublicKey& key, const Version& current) {
    if (busy_) return;
    run(true, [fetch = fetch_, key, current](Result& r) { r.check = checkForUpdate(fetch, key, current, r.release); });
}

void Worker::download(const Release& release, const std::wstring& dir) {
    if (busy_) return;
    run(false, [fetch = fetch_, release, dir](Result& r) {
        r.release = release;
        r.download = downloadUpdate(fetch, release, dir, r.exe);
    });
}

std::optional<Worker::Result> Worker::poll() {
    if (!busy_) return {};
    const std::lock_guard lock(box_->m);
    if (!box_->done) return {};
    std::optional<Result> r = std::move(box_->done);
    box_->done.reset();
    busy_ = false;
    return r;
}

}  // namespace om::update
