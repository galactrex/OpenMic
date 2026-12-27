#pragma once
#include <cstdint>
#include <span>

namespace om::app {

// The OpenMicApo.dll built into this exe; empty when there is none. Lives as long as the process.
std::span<const uint8_t> embeddedDll();

}  // namespace om::app
