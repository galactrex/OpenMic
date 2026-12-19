#include "sys/acl.h"

#include <aclapi.h>
#include <sddl.h>

#include <string>

namespace om::sys {

SecurityDescriptor::SecurityDescriptor(const wchar_t* sddl) noexcept {
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd_, nullptr)) sd_ = nullptr;
}

SecurityDescriptor::~SecurityDescriptor() {
    if (sd_) LocalFree(sd_);
}

SECURITY_ATTRIBUTES SecurityDescriptor::attributes() const noexcept {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd_;
    sa.bInheritHandle = FALSE;
    return sa;
}

namespace {

bool processIsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD len = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &len);
    CloseHandle(token);
    return ok && e.TokenIsElevated != 0;
}

struct HandleCloser {
    HANDLE h;
    ~HandleCloser() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

}  // namespace

bool secureDirectory(std::wstring_view path, const wchar_t* sddl) {
    std::wstring dir(path);
    const SecurityDescriptor sd(sddl);
    if (!sd.valid()) return false;

    SECURITY_ATTRIBUTES sa = sd.attributes();
    if (CreateDirectoryW(dir.c_str(), &sa)) return true;
    if (GetLastError() != ERROR_ALREADY_EXISTS) return false;

    // ProgramData lets standard users create folders, so whatever already sits at this path may
    // have been planted. Open the object itself, never what a junction or symlink points at, and
    // do every check and change through that one handle so it cannot be swapped in between.
    const bool elevated = processIsElevated();
    const DWORD access = READ_CONTROL | WRITE_DAC | (elevated ? WRITE_OWNER : 0);
    const HandleCloser file{CreateFileW(dir.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (file.h == INVALID_HANDLE_VALUE) return false;

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.h, &info)) return false;
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        SetLastError(ERROR_REPARSE_POINT_ENCOUNTERED);
        return false;
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        SetLastError(ERROR_DIRECTORY);
        return false;
    }

    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorDacl(sd.get(), &present, &dacl, &defaulted) ||
        !GetSecurityDescriptorControl(sd.get(), &control, &revision))
        return false;
    if (!present) {
        SetLastError(ERROR_INVALID_SECURITY_DESCR);
        return false;
    }
    SECURITY_INFORMATION what =
        DACL_SECURITY_INFORMATION | ((control & SE_DACL_PROTECTED) != 0 ? PROTECTED_DACL_SECURITY_INFORMATION
                                                                         : UNPROTECTED_DACL_SECURITY_INFORMATION);
    // A squatter who owns the folder keeps implicit WRITE_DAC and could loosen the DACL again, so
    // the elevated installer also hands ownership to Administrators. A standard process cannot
    // assign that owner and only rewrites the DACL.
    BYTE adminSid[SECURITY_MAX_SID_SIZE];
    DWORD adminSidSize = sizeof(adminSid);
    PSID owner = nullptr;
    if (elevated) {
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid, &adminSidSize)) return false;
        owner = adminSid;
        what |= OWNER_SECURITY_INFORMATION;
    }
    // Like SetNamedSecurityInfoW, SetSecurityInfo re-propagates inheritable ACEs to the files
    // already inside.
    const DWORD err = SetSecurityInfo(file.h, SE_FILE_OBJECT, what, owner, nullptr, dacl, nullptr);
    if (err != ERROR_SUCCESS) {
        SetLastError(err);
        return false;
    }
    return true;
}

}  // namespace om::sys
