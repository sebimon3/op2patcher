#include "notes_store.h"
#include "notes_book.h"
#include <windows.h>

namespace notes {
namespace {
// Empty data denotes absence. An existing empty, unreadable or malformed
// notebook is never treated as permission to start over.
bool read_file(const std::filesystem::path& path, std::string& data) {
    data.clear();
    HANDLE f = CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError()==ERROR_FILE_NOT_FOUND;
    BY_HANDLE_FILE_INFORMATION info{};
    bool ok = GetFileInformationByHandle(f,&info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !info.nFileSizeHigh && info.nFileSizeLow && info.nFileSizeLow <= capacity;
    if (ok) {
        data.resize(info.nFileSizeLow);
        DWORD got = 0;
        ok = ReadFile(f,data.data(),info.nFileSizeLow,&got,nullptr) && got==info.nFileSizeLow;
    }
    CloseHandle(f);
    return ok;
}

bool replace(const std::filesystem::path& path, const std::string& bytes, bool overwrite) {
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()) + L".tmp";
    HANDLE f = CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f,bytes.data(),DWORD(bytes.size()),&written,nullptr) &&
        written==bytes.size() && FlushFileBuffers(f);
    CloseHandle(f);
    if (ok && MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_WRITE_THROUGH |
                          (overwrite ? MOVEFILE_REPLACE_EXISTING : 0))) return true;
    DeleteFileW(temp.c_str());
    return false;
}
} // namespace

void Store::start(const std::filesystem::path& directory, Status& status, bool stashes) {
    *this = {};
    stashes_ = stashes;
    file_ = directory / (stashes ? L"stashes.json" : L"notes.json");
    Book book;
    StashNames names;
    if (directory.empty() || !read_file(file_, original_) ||
        (!original_.empty() && !(stashes ? names.load(original_) : book.load(original_)))) {
        status.result.store(Result::Invalid);
        return;
    }
    status.initial.publish(stashes ? names.encode() : book.encode());
    status.result.store(Result::Ready);
}

Result Store::save(const std::string& data) {
    Book check;
    StashNames names;
    if (stashes_ ? (!names.load(data) || names.encode()!=data) :
                   (!check.load(data) || check.encode()!=data)) return Result::Failed;
    // Serialize the compare/replace operation across simultaneous launchers.
    auto lockPath = file_;
    lockPath += L".lock";
    HANDLE lock = CreateFileW(lockPath.c_str(),GENERIC_WRITE | DELETE,0,nullptr,CREATE_NEW,
                              FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,nullptr);
    if (lock == INVALID_HANDLE_VALUE) return Result::Failed;
    std::string current;
    auto backup = file_;
    backup += L".bak";
    Result result = Result::Failed;
    if (read_file(file_,current)) {
        if (current!=original_) result = Result::Conflict;
        else if (data==current || ((current.empty() || replace(backup,current,true)) &&
                                    replace(file_,data,!current.empty()))) {
            original_ = data;
            result = Result::Ready;
        }
    }
    CloseHandle(lock);
    return result;
}

bool Store::tick(Status& status, const Changes& changes, uint64_t now, bool final) {
    const auto revision = changes.latest.revision.load();
    if (!revision || revision==status.saved.load()) return true;
    if (status.result.load()==Result::Invalid || (revision&1)) return false;
    if (observed_!=revision) {
        observed_ = revision;
        changed_ = now;
    }
    if (!final && (now<retry_ || (now-changed_<500 && changes.flush.load()!=revision))) return false;
    std::string data;
    uint32_t ticket = 0;
    if (!changes.latest.read(data,ticket) || ticket!=revision) return false;
    const auto result = save(data);
    if (result==Result::Ready) status.saved.store(ticket);
    status.result.store(result);
    retry_ = result==Result::Ready ? 0 : now+2000;
    return result==Result::Ready;
}
} // namespace notes
