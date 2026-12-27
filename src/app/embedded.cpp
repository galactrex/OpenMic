#include "embedded.h"

#include "resource.h"

#include <windows.h>

namespace om::app {

std::span<const uint8_t> embeddedDll() {
    const HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_APO_DLL), RT_RCDATA);
    if (!res) return {};
    const DWORD size = SizeofResource(nullptr, res);
    const HGLOBAL loaded = LoadResource(nullptr, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || size == 0) return {};
    return {static_cast<const uint8_t*>(data), size};
}

}  // namespace om::app
