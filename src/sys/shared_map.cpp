#include "sys/shared_map.h"

#include "sys/acl.h"

#include <atomic>
#include <string>

namespace om::sys {

using common::SharedBlock;

namespace {

static_assert(sizeof(SharedBlock) <= MAXDWORD);

constexpr DWORD kViewAccess = FILE_MAP_READ | FILE_MAP_WRITE;

// Another process may be stamping or checking the same header at the same moment, so every
// header access is atomic.
void stamp(uint32_t& field, uint32_t value) {
    uint32_t expected = 0;
    std::atomic_ref<uint32_t>(field).compare_exchange_strong(expected, value);
}

uint32_t load(uint32_t& field) { return std::atomic_ref<uint32_t>(field).load(); }

// Maps the block and checks its header; magic is stamped last, so a reader that sees it also
// sees the other two fields.
SharedBlock* mapBlock(HANDLE mapping, bool stampHeader) {
    void* v = MapViewOfFile(mapping, kViewAccess, 0, 0, sizeof(SharedBlock));
    if (!v) return nullptr;  // includes a section smaller than the block
    auto* b = static_cast<SharedBlock*>(v);
    if (stampHeader) {
        stamp(b->size, static_cast<uint32_t>(sizeof(SharedBlock)));
        stamp(b->layoutVersion, common::kLayoutVersion);
        stamp(b->magic, common::kMagic);
    }
    if (load(b->magic) != common::kMagic || load(b->layoutVersion) != common::kLayoutVersion ||
        load(b->size) != sizeof(SharedBlock)) {
        UnmapViewOfFile(v);
        SetLastError(ERROR_INVALID_DATA);
        return nullptr;
    }
    return b;
}

// Shared tail of both entry points: map, or close the handle and keep the mapping error.
HANDLE finish(HANDLE mapping, bool stampHeader, SharedBlock** view) {
    if (!mapping) return nullptr;
    SharedBlock* b = mapBlock(mapping, stampHeader);
    if (!b) {
        const DWORD err = GetLastError();
        CloseHandle(mapping);
        SetLastError(err);
        return nullptr;
    }
    *view = b;
    return mapping;
}

// An empty name would create an unnamed section that the other process can never find.
bool checkArgs(std::wstring_view name, SharedBlock** view) {
    if (!view) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return false;
    }
    *view = nullptr;
    if (name.empty() || name.find(L'\0') != std::wstring_view::npos) {
        SetLastError(ERROR_INVALID_NAME);
        return false;
    }
    return true;
}

}  // namespace

HANDLE createOrOpenMapping(std::wstring_view name, SharedBlock** view) {
    if (!checkArgs(name, view)) return nullptr;
    const SecurityDescriptor sd(kMappingSddl);
    if (!sd.valid()) return nullptr;
    SECURITY_ATTRIBUTES sa = sd.attributes();
    const std::wstring n(name);
    // A fresh page-file section is zero-filled, which is the "nothing written yet" state of every
    // SharedBlock field. When the name already exists this opens it and ignores sa and the size.
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, static_cast<DWORD>(sizeof(SharedBlock)),
                                  n.c_str());
    return finish(h, true, view);
}

HANDLE openMapping(std::wstring_view name, SharedBlock** view) {
    if (!checkArgs(name, view)) return nullptr;
    const std::wstring n(name);
    return finish(OpenFileMappingW(kViewAccess, FALSE, n.c_str()), false, view);
}

void closeMapping(HANDLE mapping, SharedBlock* view) noexcept {
    if (view) UnmapViewOfFile(view);
    if (mapping) CloseHandle(mapping);
}

}  // namespace om::sys
