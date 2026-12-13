#include "wiki_host.h"
#include <objbase.h>
#include <sddl.h>
#include <aclapi.h>
#include <filesystem>
#include <vector>

namespace wiki {
namespace {
// Chrome relaunches elevated clients outside the owner job. Start directly
// with the user's limited token, or decline if no standard context exists.
struct BrowserUser {
    HANDLE limited = nullptr;
    std::wstring channelSecurity;
    ~BrowserUser() { if (limited) CloseHandle(limited); }
    bool prepare() {
        HANDLE self{};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE |
                              TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, &self)) return false;
        DWORD bytes{};
        TOKEN_ELEVATION elevation{};
        bool ok = GetTokenInformation(self, TokenElevation, &elevation, sizeof(elevation), &bytes);
        if (ok && elevation.TokenIsElevated) {
            TOKEN_MANDATORY_LABEL medium{};
            medium.Label.Attributes = SE_GROUP_INTEGRITY;
            ok = CreateRestrictedToken(self, LUA_TOKEN | DISABLE_MAX_PRIVILEGE,
                                       0, nullptr, 0, nullptr, 0, nullptr, &limited) &&
                 ConvertStringSidToSidW(L"S-1-16-8192", &medium.Label.Sid) &&
                 SetTokenInformation(limited, TokenIntegrityLevel, &medium,
                                     sizeof(medium) + GetLengthSid(medium.Label.Sid));
            if (medium.Label.Sid) LocalFree(medium.Label.Sid);
            // An elevated token can default to Administrators-only access.
            // A restricted process needs access to its own newly created objects.
            alignas(TOKEN_USER) BYTE storage[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
            auto* identity = reinterpret_cast<TOKEN_USER*>(storage);
            EXPLICIT_ACCESSW access{};
            access.grfAccessPermissions = GENERIC_ALL;
            access.grfAccessMode = SET_ACCESS;
            TOKEN_DEFAULT_DACL acl{};
            if (ok && GetTokenInformation(limited, TokenUser, identity, sizeof(storage), &bytes)) {
                BuildTrusteeWithSidW(&access.Trustee, identity->User.Sid);
                LPWSTR sid = nullptr;
                if (!ConvertSidToStringSidW(identity->User.Sid, &sid)) { CloseHandle(self); return false; }
                channelSecurity = std::wstring(L"D:(A;;GA;;;") + sid + L")S:(ML;;NW;;;ME)";
                LocalFree(sid);
                ok = SetEntriesInAclW(1, &access, nullptr, &acl.DefaultDacl) == ERROR_SUCCESS &&
                     SetTokenInformation(limited, TokenDefaultDacl, &acl, sizeof(acl));
                if (acl.DefaultDacl) LocalFree(acl.DefaultDacl);
            } else ok = false;
        }
        CloseHandle(self);
        return ok;
    }
};
}
std::wstring Host::directory() {
    wchar_t path[32768]{};
    const auto n = GetModuleFileNameW(nullptr, path, _countof(path));
    if (!n || n >= _countof(path)) return {};
    return std::filesystem::path(path).parent_path().wstring() + L"\\wiki";
}

bool Host::installed() {
    const auto dir = directory();
    if (dir.empty()) return false;
    for (auto file : {L"op2wiki.exe", L"op2wiki.dll", L"libcef.dll", L"chrome_elf.dll",
                      L"chrome_100_percent.pak", L"chrome_200_percent.pak", L"icudtl.dat",
                      L"resources.pak", L"locales\\en-US.pak", L"v8_context_snapshot.bin"}) {
        WIN32_FILE_ATTRIBUTE_DATA attrs{};
        if (!GetFileAttributesExW((dir + L"\\" + file).c_str(), GetFileExInfoStandard, &attrs) ||
            (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            !(attrs.nFileSizeLow || attrs.nFileSizeHigh)) return false;
    }
    return true;
}

bool Host::start() {
    GUID id{};
    wchar_t uuid[40]{}, local[32768]{};
    auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, _countof(local));
    if (!n || n >= _countof(local) || !installed() || FAILED(CoCreateGuid(&id)) ||
        !StringFromGUID2(id, uuid, _countof(uuid))) return false;
    swprintf_s(offer_.name, L"Local\\OP2Wiki%s", uuid);
    BrowserUser user;
    if (!user.prepare()) return false;
    SECURITY_ATTRIBUTES sa{sizeof(sa)};
    if (user.limited && !ConvertStringSecurityDescriptorToSecurityDescriptorW(
        user.channelSecurity.c_str(), SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr)) return false;
    section_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                  sizeof(Page), offer_.name);
    const auto exists = GetLastError() == ERROR_ALREADY_EXISTS;
    if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
    if (!section_ || exists) return false;
    auto* view = MapViewOfFile(section_, FILE_MAP_WRITE, 0, 0, sizeof(Page));
    if (!view) return false;
    page_ = new (view) Page{};
    page_->resume = bookmark_;

    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_JOB_MEMORY;
    limits.JobMemoryLimit = 768ull << 20;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return false;

    auto root = std::filesystem::path(local) / L"OP2Launcher" / L"Wiki";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec || !std::filesystem::create_directory(root / uuid, ec)) return false;
    profile_ = (root / uuid).wstring();
    // Only the helper receives the channel name. No global or game environment changes.
    std::wstring env;
    auto block = GetEnvironmentStringsW();
    if (!block) return false;
    for (auto* p = block; *p; p += wcslen(p) + 1)
        if (_wcsnicmp(p, L"OP2_WIKI_", 9)) env.append(p, wcslen(p) + 1);
    FreeEnvironmentStringsW(block);
    env += L"OP2_WIKI_CHANNEL=";
    env += offer_.name;
    env += L'\0';
    env += L"OP2_WIKI_ROOT=" + profile_;
    env += L'\0';
    const auto dir = directory();
    const auto exe = dir + L"\\op2wiki.exe";
    auto cmd = L"\"" + exe + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION pi{};
    constexpr DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    if (user.limited) {
        if (!CreateProcessAsUserW(user.limited, exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                  flags, env.data(), dir.c_str(), &startup, &pi)) return false;
    } else if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                               flags, env.data(), dir.c_str(), &startup, &pi)) return false;
    process_ = pi.hProcess;
    const bool success = AssignProcessToJobObject(job_, process_) && ResumeThread(pi.hThread) != DWORD(-1);
    CloseHandle(pi.hThread);
    if (!success) TerminateProcess(process_, 1);
    started_ = GetTickCount64();
    return success;
}

void Host::dispose() {
    if (job_) CloseHandle(job_);
    if (process_) CloseHandle(process_);
    if (page_) UnmapViewOfFile(page_);
    if (section_) CloseHandle(section_);
    job_ = process_ = section_ = nullptr;
    page_ = nullptr;
    closing_ = started_ = idleSince_ = 0;
    offer_ = {};
    if (!profile_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(profile_, ec);
        profile_.clear();
    }
}
void Host::reset() {
    if (process_) {
        page_->stop.store(1);
        WaitForSingleObject(process_, 1000);
    }
    dispose();
    bookmark_ = {};
    preload_ = true;
}

Offer Host::tick(bool requested) {
    const auto now = GetTickCount64();
    // Called only for a running, Wiki-enabled game. After idle shutdown
    // (or a failed preload), require an actual tab open to start again.
    const bool preload = preload_;
    preload_ = false;
    if (process_) {
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            const bool failed = !closing_;
            if (page_->current.url[0]) bookmark_ = page_->current;
            dispose();
            if (failed && requested) offer_.state = State::Failed;
        } else if (closing_) {
            if (now - closing_ > 2000) dispose();
            return {};
        } else {
            if (requested) idleSince_ = 0;
            else if (!idleSince_) idleSince_ = now;
            else if (now - idleSince_ >= idleLimit) {
                page_->stop.store(1);
                closing_ = now;
                return {};
            }
            if (page_->paints.load()) offer_.state = State::Ready;
            else if (now - started_ > 15000) {
                dispose();
                if (requested) offer_.state = State::Failed;
            }
        }
    }
    if (!process_ && !requested && !preload) offer_ = {};
    else if (offer_.state == State::Off && (requested || preload)) {
        if (start()) {
            offer_.state = State::Starting;
            if (!requested) idleSince_ = started_;
        }
        else {
            const auto code = GetLastError();
            dispose();
            if (requested) offer_.state = State::Failed;
            SetLastError(code);
        }
    }
    return offer_;
}
} // namespace wiki
