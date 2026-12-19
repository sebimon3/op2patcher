#include "save_history.h"
#include "save_state.h"
#include "game_paths.h"
#include <windows.h>
#include <algorithm>
#include <thread>
#include <stdexcept>
#include <map>
#include <string_view>

namespace history {
namespace fs=std::filesystem;
using saves::Bytes;
using namespace std::chrono_literals;

void Options::load(const JsonValue& root) {
    *this={};
    auto settings=root.find("saveHistory");
    if (!settings || settings->type!=JsonValue::Object) return;
    enabled=settings->boolean_value("enabled");
}
std::string Options::json() const {
    return std::string("{\"enabled\": ")+(enabled?"true":"false")+"}";
}

namespace {
// Listing and opening snapshots run on separate workers from rotation.
// Never expose a half-pruned ring or let a reader block deletion on Windows.
std::mutex archiveMutex;
constexpr unsigned screenshotSize=153728;
constexpr unsigned maxSave=saves::limit-1024*1024;
struct Header {
    char magic[8];
    uint64_t modified;
    uint32_t size,image;
    char digest[64];
    wchar_t name[260];
};
static_assert(sizeof(Header)==608);
void need(bool ok) {
    if (!ok) throw std::runtime_error("History unavailable. Check integrity, permissions and disk space.");
}
struct Handle {
    HANDLE h;
    ~Handle() { if (h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
};
fs::path location(const std::string& folder,bool create) {
    wchar_t local[32768];
    auto n=GetEnvironmentVariableW(L"LOCALAPPDATA",local,_countof(local));
    need(n && n<_countof(local) && fs::path(local).is_absolute() && !folder.empty());
    auto game=fs::canonical(fs::path(folder)).native();
    auto p=reinterpret_cast<const unsigned char*>(game.data());
    auto key=saves::hash(Bytes(p,p+game.size()*sizeof(wchar_t)));
    need(key.size()==64);
    auto localPath=fs::canonical(fs::path(local));
    fs::path path(L"\\\\?\\"+localPath.native());
    for (auto part:{std::wstring(L"OP2Patcher"),std::wstring(L"SaveHistory"),std::wstring(key.begin(),key.end())}) {
        path/=part;
        if (create) need(CreateDirectoryW(path.c_str(),nullptr) || GetLastError()==ERROR_ALREADY_EXISTS);
        auto a=GetFileAttributesW(path.c_str());
        if (!create && a==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND) return {};
        need(a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY) && !(a&FILE_ATTRIBUTE_REPARSE_POINT));
    }
    // Keep archives produced by older launcher versions intact. The new
    // quicksave-only ring has its own directory and never scans legacy data.
    path/=L"QuickSaveRing";
    if (create) need(CreateDirectoryW(path.c_str(),nullptr) || GetLastError()==ERROR_ALREADY_EXISTS);
    auto a=GetFileAttributesW(path.c_str());
    if (!create && a==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND) return {};
    need(a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY) && !(a&FILE_ATTRIBUTE_REPARSE_POINT));
    return path;
}
bool hex(const std::string& s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==std::string::npos;
}
bool profileHex(const std::string& s) {
    return s.size()==32 && s.find_first_not_of("0123456789abcdef")==std::string::npos;
}
bool eligible(std::wstring name) {
    for (auto& c:name) if (c>=L'A' && c<=L'Z') c+=32;
    constexpr std::wstring_view suffix=L"_quicksave.sav";
    return name==L"quicksave.sav" ||
        (name.size()>suffix.size() && name.compare(name.size()-suffix.size(),suffix.size(),suffix)==0);
}
fs::path profileRoot(const fs::path& root,const std::wstring& name,bool create) {
    std::wstring normalized=name;
    for (auto& c:normalized) if (c>=L'A' && c<=L'Z') c+=32;
    constexpr std::wstring_view suffix=L"_quicksave.sav";
    std::wstring profile=normalized==L"quicksave.sav" ? L"" : normalized.substr(0,normalized.size()-suffix.size());
    const std::wstring keyText=L"OP2Patcher QuickSave Profile:"+profile;
    auto p=reinterpret_cast<const unsigned char*>(keyText.data());
    Bytes encoded(p,p+keyText.size()*sizeof(wchar_t));
    auto key=saves::hash(encoded);
    need(hex(key));
    key.resize(32);
    auto path=root/fs::path(key);
    if (create) need(CreateDirectoryW(path.c_str(),nullptr) || GetLastError()==ERROR_ALREADY_EXISTS);
    auto a=GetFileAttributesW(path.c_str());
    if (!create && a==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND) return {};
    need(a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY) && !(a&FILE_ATTRIBUTE_REPARSE_POINT));
    return path;
}
bool profileDirectory(const fs::path& path) {
    auto key=path.filename().u8string();
    if (!profileHex(key)) return false;
    auto a=GetFileAttributesW(path.c_str());
    if (a==INVALID_FILE_ATTRIBUTES || !(a&FILE_ATTRIBUTE_DIRECTORY) || (a&FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    return true;
}
Entry parse(const fs::path& path,const Header& h,uint64_t size) {
    need(!memcmp(h.magic,"OP2H001",8) && h.modified && h.size && h.size<=maxSave &&
         (!h.image || h.image==screenshotSize) && size==sizeof(h)+h.size+h.image && !h.name[259]);
    std::wstring name=h.name;
    need(name.size()>4 && name.find_first_of(L"\\/:")==name.npos &&
         !_wcsicmp(name.c_str()+name.size()-4,L".sav"));
    std::string digest(h.digest,64);
    need(hex(digest));
    return {path,name,digest,h.modified,size,h.image!=0};
}
std::vector<Entry> scan(const fs::path& root,bool* skipped) {
    std::vector<Entry> items;
    if (root.empty()) return items;
    for (auto& f:fs::directory_iterator(root)) {
        auto path=f.path();
        if (path.extension()!=L".op2h" || !hex(path.stem().u8string())) continue;
        Handle file{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        Header h{};
        DWORD got=0;
        // Directory and I/O failures must stop pruning. Only positively
        // identified bad archives are excluded from the retention budget.
        need(file.h!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(file.h,&info) &&
             !(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)));
        auto reject=[&]{ if (skipped) *skipped=true; };
        if (info.nFileSizeHigh || info.nFileSizeLow<sizeof h || info.nFileSizeLow>saves::limit) {
            reject();
            continue;
        }
        Bytes bytes(info.nFileSizeLow);
        need(ReadFile(file.h,bytes.data(),info.nFileSizeLow,&got,nullptr) && got==info.nFileSizeLow);
        const auto hash=saves::hash(bytes);
        need(!hash.empty());
        if (hash!=path.stem().u8string()) { reject(); continue; }
        memcpy(&h,bytes.data(),sizeof h);
        Entry entry{};
        try { entry=parse(path,h,bytes.size()); }
        catch (const std::runtime_error&) { reject(); continue; }
        if (!eligible(entry.name) || profileRoot(root.parent_path(),entry.name,false)!=root ||
            saves::decode(Bytes(bytes.begin()+sizeof h,bytes.begin()+sizeof h+h.size)).digest!=entry.digest) {
            reject();
            continue;
        }
        items.push_back(std::move(entry));
    }
    std::sort(items.begin(),items.end(),[](auto& a,auto& b){return a.modified>b.modified;});
    return items;
}
Bytes verified(const Entry& item) {
    auto bytes=saves::read(item.path,saves::limit);
    need(bytes.size()==item.size && bytes.size()>=sizeof(Header) &&
         saves::hash(bytes)==item.path.stem().u8string());
    Header header;
    memcpy(&header,bytes.data(),sizeof header);
    auto check=parse(item.path,header,bytes.size());
    need(item.digest==check.digest && item.name==check.name && item.modified==check.modified &&
         item.screenshot==check.screenshot);
    return bytes;
}
void write(const fs::path& path,const unsigned char* data,DWORD size) {
    Handle f{CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)};
    DWORD done=0;
    need(f.h!=INVALID_HANDLE_VALUE && WriteFile(f.h,data,size,&done,nullptr) &&
         done==size && FlushFileBuffers(f.h));
}
void prune(const fs::path& root,bool& skipped) {
    need(profileDirectory(root));
    auto entries=scan(root,&skipped);
    std::vector<const Entry*> remove;
    std::set<std::string> digests;
    size_t kept=0;
    for (size_t i=0;i<entries.size();++i) {
        const auto& e=entries[i];
        if (!digests.insert(e.digest).second || kept>=5) remove.push_back(&e);
        else ++kept;
    }
    for (auto i=remove.rbegin();i!=remove.rend();++i) {
        verified(**i);
        need(DeleteFileW((*i)->path.c_str())!=0);
    }
}
bool capture(const fs::path& root,fs::path path,uint64_t modified,bool& skipped) {
    uint64_t stamp=0,shotTime=0;
    auto bytes=saves::observe(path,maxSave,stamp);
    if (stamp!=modified || bytes.empty()) return false;
    auto imagePath=path;
    imagePath.replace_extension(L".dds");
    auto image=saves::observe(imagePath,screenshotSize,shotTime);
    if (image.size()!=screenshotSize || memcmp(image.data(),"DDS ",4) ||
        memcmp(image.data()+84,"DXT1",4) || std::max(stamp,shotTime)-std::min(stamp,shotTime)>20000000)
        image.clear();
    auto state=saves::decode(bytes);
    if (state.digest.empty()) return false;
    std::this_thread::sleep_for(200ms);
    uint64_t second=0;
    if (bytes!=saves::observe(path,maxSave,second) || second!=stamp) return false;
    if (!image.empty() && (image!=saves::observe(imagePath,screenshotSize,second) || second!=shotTime))
        image.clear();
    Header h{"OP2H001",stamp,uint32_t(bytes.size()),uint32_t(image.size())};
    memcpy(h.digest,state.digest.data(),64);
    auto filename=path.filename().native();
    need(filename.size()<std::size(h.name));
    std::copy(filename.begin(),filename.end(),h.name);
    Bytes bundle(sizeof h);
    memcpy(bundle.data(),&h,sizeof h);
    bundle.insert(bundle.end(),bytes.begin(),bytes.end());
    bundle.insert(bundle.end(),image.begin(),image.end());
    auto id=saves::hash(bundle);
    need(hex(id));
    auto final=root/(id+".op2h");
    std::lock_guard lock(archiveMutex);
    if (fs::exists(final)) {
        auto existing=scan(root,&skipped);
        auto found=std::find_if(existing.begin(),existing.end(),[&](const Entry& item){return item.path==final;});
        if (found==existing.end()) { skipped=true; return false; }
        verified(*found);
        return true;
    }
    auto tmp=root/(id+"-"+std::to_string(GetTickCount64())+".tmp");
    write(tmp,bundle.data(),DWORD(bundle.size()));
    need(saves::read(tmp,saves::limit)==bundle);
    need(MoveFileExW(tmp.c_str(),final.c_str(),MOVEFILE_WRITE_THROUGH)!=0);
    prune(root,skipped);
    return true;
}
}

std::vector<Entry> list(const std::string& folder,bool* skipped,const std::wstring& profile) {
    std::lock_guard lock(archiveMutex);
    auto root=location(folder,false);
    std::vector<Entry> items;
    if (root.empty()) return items;
    if (!profile.empty()) {
        need(eligible(profile));
        return scan(profileRoot(root,profile,false),skipped);
    }
    for (auto& f:fs::directory_iterator(root)) {
        if (!profileDirectory(f.path())) continue;
        auto entries=scan(f.path(),skipped);
        items.insert(items.end(),entries.begin(),entries.end());
    }
    std::sort(items.begin(),items.end(),[](auto& a,auto& b){return a.modified>b.modified;});
    return items;
}
std::string recover(const Entry& item) {
    std::lock_guard lock(archiveMutex);
    auto bytes=verified(item);
    auto end=bytes.size()-(item.screenshot?screenshotSize:0);
    Bytes save(bytes.begin()+sizeof(Header),bytes.begin()+end);
    need(saves::decode(save).digest==item.digest);
    // Export only to a newly created launcher-owned directory. Never use
    // the original filename as an output path or replace a player's file.
    auto dir=item.path.parent_path()/(L"Recovered-"+std::to_wstring(item.modified)+L"-"+std::to_wstring(GetTickCount64()));
    need(CreateDirectoryW(dir.c_str(),nullptr)!=0);
    auto path=dir/L"recovered.sav";
    write(path,save.data(),DWORD(save.size()));
    need(saves::read(path,maxSave)==save);
    if (item.screenshot) {
        auto shot=dir/L"recovered.dds";
        write(shot,bytes.data()+end,screenshotSize);
        need(saves::read(shot,screenshotSize)==Bytes(bytes.begin()+end,bytes.end()));
    }
    return dir.u8string();
}
std::vector<unsigned char> snapshot(const Entry& item,std::vector<unsigned char>& dds) {
    std::lock_guard lock(archiveMutex);
    auto bytes=verified(item);
    auto end=bytes.size()-(item.screenshot?screenshotSize:0);
    Bytes save(bytes.begin()+sizeof(Header),bytes.begin()+end);
    need(saves::decode(save).digest==item.digest);
    dds.clear();
    if (item.screenshot) dds.assign(bytes.begin()+end,bytes.end());
    return save;
}
bool Monitor::busy() const {
    return worker_.valid() && worker_.wait_for(0s)!=std::future_status::ready;
}
Monitor::~Monitor() { stop(); if (worker_.valid()) worker_.wait(); }
std::string Monitor::status() const { std::lock_guard lock(mutex_); return message_; }
void Monitor::report(std::string text) { std::lock_guard lock(mutex_); message_=std::move(text); }

void Monitor::start(const std::string& folder) {
    if (busy()) { report("Previous history session finishing. This session is not monitored."); return; }
    report({});
    if (!options.enabled) return;
    stopping_=false;
    try {
        worker_=std::async(std::launch::async,[this,folder] {
            try {
                const auto root=location(folder,true);
                Handle owner{CreateFileW((root/L"writer.lock").c_str(),GENERIC_WRITE,0,nullptr,
                    OPEN_ALWAYS,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
                need(owner.h!=INVALID_HANDLE_VALUE);
                bool skipped=false;
                for (auto& dir:fs::directory_iterator(root)) {
                    if (profileDirectory(dir.path())) {
                        std::lock_guard lock(archiveMutex);
                        prune(dir.path(),skipped);
                    }
                }
                std::map<std::wstring,uint64_t> seen;
                std::map<std::wstring,ULONGLONG> retry;
                int count=0;
                for (;;) {
                    bool finishing=stopping_.load();
                    auto deadline=GetTickCount64()+(finishing ? 1500 : 750);
                    auto files=game_paths::startup_saves(folder);
                    bool incomplete=false;
                    for (auto& file:files.files) {
                        if (!finishing && stopping_) break;
                        if (!eligible(file.name) || seen[file.name]==file.modified) continue;
                        if (GetTickCount64()>=deadline) { incomplete=true; break; }
                        if (!finishing && retry[file.name]>GetTickCount64()) { incomplete=true; continue; }
                        auto profile=profileRoot(root,file.name,true);
                        if (!capture(profile,fs::path(files.folder)/file.name,file.modified,skipped)) {
                            incomplete=true;
                            retry[file.name]=GetTickCount64()+3000;
                            continue;
                        }
                        seen[file.name]=file.modified;
                        ++count;
                    }
                    report(std::string(finishing?"History finished. ":"Monitoring. ")+std::to_string(count)+
                        " snapshots checked."+(skipped?" Damaged quicksaves skipped and kept on disk.":"")+
                        (incomplete?" Some saves are busy or unsupported.":"")+
                        (files.files.empty()?" "+files.reason:""));
                    if (finishing) break;
                    for (int i=0;i<10 && !stopping_;++i) std::this_thread::sleep_for(100ms);
                }
            } catch (...) { report("History stopped. Check local storage, archive integrity and other launchers."); }
        });
    } catch (...) { report("Could not start save history."); }
}
}
