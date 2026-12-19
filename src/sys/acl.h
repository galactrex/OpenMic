#pragma once
// Security descriptors for the data folder and the shared mapping. The APO runs inside audiodg
// as LOCAL SERVICE and the app as the signed-in user, so both objects need explicit ACLs that
// let each side in with exactly the access it needs.
#include <windows.h>

#include <string_view>

namespace om::sys {

// Data folder, inherited by every file in it: SYSTEM and Administrators full control,
// interactive users modify the files (the app saves settings without elevation), LOCAL SERVICE read
// (audiodg loads them). Protected, so ACEs from ProgramData do not leak in. Owned by
// Administrators: whatever the elevated token's default owner is (under the "object creator"
// policy it is the user), a non-administrator owner would keep implicit WRITE_DAC. A creator that
// cannot assign that owner (not elevated) passes withoutAdminOwner(kDataDirSddl).
// Interactive users get modify on what is inside (inherit-only), and on the folder itself only
// list, add a file and add a subfolder (0x1200af): no DELETE, so a user can never rename the folder
// and put a junction in its place for audiodg to read through. OWNER RIGHTS (not inherited) is the
// owner, Administrators, so it changes nothing in production; it lets a non-elevated creator (the
// tests, through withoutAdminOwner) remove the folder again.
inline constexpr wchar_t kDataDirSddl[] =
    L"O:BAD:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;FA;;;OW)(A;;0x1200af;;;IU)(A;OICIIO;0x1301bf;;;IU)(A;OICI;FR;;;LS)";
// The vendor folder above it (%ProgramData%\Galactrex), owned by Administrators like the data
// folder: SYSTEM and Administrators full control, users read and list, LOCAL SERVICE read. Only
// administrators may add, rename or delete what is in it, so a standard user cannot swap the data
// folder for a junction. OWNER RIGHTS (not inherited) is the owner, Administrators, so it changes
// nothing in production; it lets a non-elevated creator (the tests, through withoutAdminOwner)
// build the tree below.
inline constexpr wchar_t kVendorDirSddl[] =
    L"O:BAD:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;FA;;;OW)(A;OICI;0x1200a9;;;BU)(A;OICI;FR;;;LS)";
// Mapping: the APO (LOCAL SERVICE) owns it; interactive users read and write it.
inline constexpr wchar_t kMappingSddl[] = L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GRGW;;;IU)";

// sddl without a leading "O:BA" owner part, for a creator that cannot assign Administrators as
// owner (a process that is not elevated). The rest of the string is returned as it is.
constexpr const wchar_t* withoutAdminOwner(const wchar_t* sddl) noexcept {
    return sddl[0] == L'O' && sddl[1] == L':' && sddl[2] == L'B' && sddl[3] == L'A' ? sddl + 4 : sddl;
}

// Owns a self-relative security descriptor parsed from SDDL and frees it with LocalFree.
class SecurityDescriptor {
public:
    explicit SecurityDescriptor(const wchar_t* sddl) noexcept;
    ~SecurityDescriptor();
    SecurityDescriptor(const SecurityDescriptor&) = delete;
    SecurityDescriptor& operator=(const SecurityDescriptor&) = delete;

    // False when the SDDL did not parse; GetLastError() from the parse is preserved for the caller.
    bool valid() const noexcept { return sd_ != nullptr; }
    PSECURITY_DESCRIPTOR get() const noexcept { return sd_; }
    // Non-inheritable attributes pointing at this descriptor; valid while *this lives.
    SECURITY_ATTRIBUTES attributes() const noexcept;

private:
    PSECURITY_DESCRIPTOR sd_ = nullptr;
};

// Creates the directory with the SDDL's DACL, or, when it already exists, replaces its DACL
// (re-propagating to the files inside) so a repair also fixes a tampered folder; an elevated
// caller also makes Administrators the owner. An existing junction or symlink is refused
// (ERROR_REPARSE_POINT_ENCOUNTERED), never followed. Creates one level only and does not check the
// parents. The elevated installer does not use it: it creates its levels through handles opened
// relative to their checked parents and never re-ACLs a folder it did not create (installer.h).
// An "O:BA" owner part needs an elevated caller: pass withoutAdminOwner(sddl) otherwise.
// False on failure, with GetLastError() set.
bool secureDirectory(std::wstring_view path, const wchar_t* sddl);

}  // namespace om::sys
