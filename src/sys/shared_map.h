#pragma once
// Creating and opening the per-mic SharedBlock mapping (src/common/shared_block.h).
//
// Contract for both functions: on success they return the mapping handle and set *view to the
// mapped block; on failure they return nullptr, set *view to nullptr (when view is not null)
// and leave GetLastError() describing the failure. Release a success with closeMapping(), which
// unmaps the view before closing the handle; the block lives on while any process still maps it.
#include "common/shared_block.h"

#include <windows.h>

#include <string_view>

namespace om::sys {

// APO side: creates the mapping with kMappingSddl, or opens it when another instance got there
// first. Either way the header (magic, layoutVersion, size) is stamped if still zero, then
// validated: a block left by a different build of the layout is refused, not reinterpreted.
HANDLE createOrOpenMapping(std::wstring_view name, common::SharedBlock** view);

// App side: opens an existing mapping for read/write and validates its header. Fails while no
// APO has created it yet (ERROR_FILE_NOT_FOUND); the app retries later.
HANDLE openMapping(std::wstring_view name, common::SharedBlock** view);

// Accepts nullptr for either argument.
void closeMapping(HANDLE mapping, common::SharedBlock* view) noexcept;

}  // namespace om::sys
