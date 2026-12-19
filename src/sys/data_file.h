#pragma once
// Reading a per-mic file from the data folder where a standard user may write. The audio engine
// (LOCAL SERVICE) reads these, so the read refuses anything that is not a plain file at its
// expected place: a reparse point, a directory, a device or pipe, or a file reached through a
// junction somewhere on the way (its final path must be inside the data folder's own final path).
// Nothing is followed with the engine's identity: the open asks for anonymous impersonation.
#include <cstddef>
#include <string>

namespace om::sys {

// path must name a file below dataDir. Reads at most maxBytes + 1 bytes: false (text empty) when
// the file is missing, refused, unreadable or longer than maxBytes.
bool readDataFile(const std::wstring& dataDir, const std::wstring& path, size_t maxBytes, std::string& text);

}  // namespace om::sys
