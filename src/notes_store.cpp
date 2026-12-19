#include "notes_store.h"
#include "notes_book.h"
#include <windows.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>

namespace notes {
namespace {
struct CloseFile {
    HANDLE handle;
    ~CloseFile() { CloseHandle(handle); }
};
// Empty data denotes absence. An existing empty, unreadable or malformed
// notebook is never treated as permission to start over.
bool read_file(const std::filesystem::path& path, std::string& data) {
    data.clear();
    HANDLE f = CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError()==ERROR_FILE_NOT_FOUND;
    CloseFile close{f};
    BY_HANDLE_FILE_INFORMATION info{};
    bool ok = GetFileInformationByHandle(f,&info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !info.nFileSizeHigh && info.nFileSizeLow && info.nFileSizeLow <= capacity;
    if (ok) {
        data.resize(info.nFileSizeLow);
        DWORD got = 0;
        ok = ReadFile(f,data.data(),info.nFileSizeLow,&got,nullptr) && got==info.nFileSizeLow;
    }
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

// Each file has a serial writer and one replaceable pending snapshot. The
// worker owns the compare-and-replace baseline, including across retries.
// No disk operation, JSON validation or encoding holds the mailbox lock.
struct Store::Writer {
    std::filesystem::path file;
    std::string original;
    bool stashes = false;
    std::mutex mutex;
    std::condition_variable idle;
    bool running = false;
    std::string pending;
    uint32_t submitted = 0, durable = 0;
    Result result = Result::Waiting;

    Result save(std::string& data);
    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context) {
        std::unique_ptr<std::shared_ptr<Writer>> owner(static_cast<std::shared_ptr<Writer>*>(context));
        (*owner)->drain();
    }
    void drain() {
        std::unique_lock lock(mutex);
        while (!pending.empty()) {
            std::string data;
            data.swap(pending);
            const auto ticket = submitted;
            lock.unlock();
            Result outcome = Result::Failed;
            try { outcome = save(data); } catch (...) {}
            lock.lock();
            if (outcome == Result::Ready) durable = ticket;
            result = outcome;
        }
        running = false;
        idle.notify_all();
    }
};

void Store::start(const std::filesystem::path& directory, Status& status, bool stashes) {
    *this = {};
    auto writer = std::make_shared<Writer>();
    writer->stashes = stashes;
    writer->file = directory / (stashes ? L"stashes.json" : L"notes.json");
    status.saved.store(0);
    Book book;
    StashNames names;
    if (directory.empty() || !read_file(writer->file, writer->original) ||
        (!writer->original.empty() && !(stashes ? names.load(writer->original) : book.load(writer->original))) ||
        !status.initial.publish(stashes ? names.encode() : book.encode())) {
        status.result.store(Result::Invalid);
        return;
    }
    writer_ = std::move(writer);
    status.result.store(Result::Ready);
}

Result Store::Writer::save(std::string& data) {
    Book check;
    StashNames names;
    if (stashes ? (!names.load(data) || names.encode()!=data) :
                   (!check.load(data) || check.encode()!=data)) return Result::Failed;
    // Serialize the compare/replace operation across simultaneous launchers.
    auto lockPath = file;
    lockPath += L".lock";
    HANDLE lock = CreateFileW(lockPath.c_str(),GENERIC_WRITE | DELETE,0,nullptr,CREATE_NEW,
                              FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,nullptr);
    if (lock == INVALID_HANDLE_VALUE) return Result::Failed;
    CloseFile close{lock};
    std::string current;
    auto backup = file;
    backup += L".bak";
    Result result = Result::Failed;
    if (read_file(file,current)) {
        if (current!=original) result = Result::Conflict;
        else if (data==current || ((current.empty() || replace(backup,current,true)) &&
                                    replace(file,data,!current.empty()))) {
            original.swap(data);
            result = Result::Ready;
        }
    }
    return result;
}

bool Store::busy() const {
    if (!writer_) return false;
    std::lock_guard lock(writer_->mutex);
    return writer_->running;
}

bool Store::tick(Status& status, const Changes& changes, uint64_t now, bool final, uint64_t deadline) {
    const auto revision = changes.latest.revision.load();
    if (!revision) return true;
    if (!writer_) return false;
    auto& w = *writer_;
    std::unique_lock lock(w.mutex);
    auto collect = [&] {
        if (w.result == Result::Waiting) return;
        if (w.durable) status.saved.store(w.durable);
        status.result.store(w.result);
        retry_ = w.result == Result::Ready ? 0 : now+2000;
        w.result = Result::Waiting;
    };
    collect();
    if (revision == status.saved.load()) return true;
    if (observed_!=revision) {
        observed_ = revision;
        changed_ = now;
    }
    if (!final && (now<retry_ || (now-changed_<500 && changes.flush.load()!=revision))) return false;
    if (!(revision&1) && (!w.running || w.submitted!=revision)) {
        lock.unlock();
        std::string data;
        uint32_t ticket = 0;
        if (!changes.latest.read(data,ticket) || ticket!=revision) return false;
        lock.lock();
        w.pending = std::move(data);
        w.submitted = ticket;
        if (!w.running) {
            auto* owner = new(std::nothrow) std::shared_ptr<Writer>(writer_);
            if (!owner || !TrySubmitThreadpoolCallback(Writer::run,owner,nullptr)) {
                delete owner;
                w.pending.clear();
                status.result.store(Result::Failed);
                retry_ = now+2000;
                return false;
            }
            w.running = true;
        }
    }
    if (!final) return false;
    // Both stores share the caller's shutdown deadline. On timeout only the
    // writer's private copies survive unmapping; never acknowledge early.
    const auto current = GetTickCount64();
    if (!deadline) deadline = current+2500;
    if (!w.idle.wait_for(lock,std::chrono::milliseconds(deadline>current ? deadline-current : 0),
                         [&]{ return !w.running; })) return false;
    collect();
    return revision == status.saved.load();
}
} // namespace notes
