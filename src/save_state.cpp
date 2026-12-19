#include "save_state.h"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>

namespace saves {
static Bytes read_file(const std::filesystem::path& path, unsigned maximum, uint64_t modified, uint64_t* observed) {
    HANDLE h = CreateFileW(path.c_str(),GENERIC_READ,observed ? FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE : FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if (h==INVALID_HANDLE_VALUE) return {};
    struct Close { HANDLE h; ~Close(){ CloseHandle(h); } } close{h};
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h)!=FILE_TYPE_DISK || !GetFileInformationByHandle(h,&info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow>maximum) return {};
    const auto t=info.ftLastWriteTime;
    if (observed) *observed=(uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;
    if (modified && modified!=((uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime)) return {};
    Bytes data(info.nFileSizeLow);
    DWORD got=0;
    if (!ReadFile(h,data.data(),info.nFileSizeLow,&got,nullptr) || got!=data.size()) return {};
    return data;
}
Bytes read(const std::filesystem::path& path,unsigned maximum,uint64_t modified) {
    return read_file(path,maximum,modified,nullptr);
}
Bytes observe(const std::filesystem::path& path,unsigned maximum,uint64_t& modified) {
    return read_file(path,maximum,0,&modified);
}

std::string hash(const Bytes& data) {
    if (data.empty() || data.size()>limit) return {};
    unsigned char digest[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(data.data()),
                   ULONG(data.size()),digest,sizeof digest)<0) return {};
    std::string result;
    constexpr char digits[]="0123456789abcdef";
    for (auto v:digest) { result+=digits[v>>4]; result+=digits[v&15]; }
    return result;
}

namespace {
struct Invalid {};
void require(bool ok) { if (!ok) throw Invalid{}; }
struct Cursor {
    const unsigned char* p=nullptr;
    size_t left=0;
    Cursor take(size_t n) {
        require(n<=left);
        Cursor result{p,n};
        p+=n; left-=n;
        return result;
    }
    unsigned byte() { return *take(1).p; }
    unsigned word() { auto a=byte(); return a|(byte()<<8); }
    unsigned number() { auto a=word(); return a|(word()<<16); }
    std::string text() {
        auto end=static_cast<const unsigned char*>(memchr(p,0,std::min<size_t>(left,512)));
        require(end!=nullptr);
        auto s=take(end-p+1);
        return {reinterpret_cast<const char*>(s.p),s.left-1};
    }
};

// Unversioned LZO1X. The two short match forms depend on the preceding
// literal run. Back references may overlap the bytes being produced.
Bytes expand(Cursor in, unsigned size) {
    require(size && size<=limit && in.left);
    Bytes data(size);
    size_t at=0;
    auto literals=[&](size_t n) {
        require(n<=size-at);
        memcpy(data.data()+at,in.take(n).p,n);
        at+=n;
    };
    auto length=[&](unsigned op,unsigned mask) -> size_t {
        if (op&mask) return op&mask;
        size_t n=mask;
        while (true) {
            unsigned x=in.byte();
            if (x) return n+x;
            n+=255;
            require(n<=size);
        }
    };
    unsigned state=0;
    if (*in.p>17) { state=in.byte()-17; literals(state); state=std::min(state,4u); }
    while (true) {
        unsigned op=in.byte(), distance;
        size_t n;
        if (op<16) {
            if (!state) { literals(length(op,15)+3); state=4; continue; }
            distance=1+(op>>2)+4*in.byte()+(state==4 ? 2048 : 0);
            n=state==4 ? 3 : 2;
            state=op&3;
        } else if (op<64) {
            n=length(op,op<32 ? 7 : 31)+2;
            unsigned operand=in.word();
            state=operand&3;
            distance=operand>>2;
            if (op<32) {
                distance+=(op&8)<<11;
                if (!distance) {
                    require(op==17 && !operand && !in.left && at==size);
                    return data;
                }
                distance+=16384;
            } else ++distance;
        } else {
            distance=1+((op>>2)&7)+8*in.byte();
            n=1+(op>>5);
            state=op&3;
        }
        require(distance<=at && n<=size-at);
        for (size_t i=0;i<n;++i,++at) data[at]=data[at-distance];
        literals(state);
    }
}

std::string utf8(const std::string& value) {
    wchar_t wide[512];
    char out[2048];
    int n=MultiByteToWideChar(1251,MB_ERR_INVALID_CHARS,value.data(),int(value.size()),wide,512);
    int m=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide,n,out,sizeof out,nullptr,nullptr);
    require(m>0 && value.find_first_of("\r\n")==std::string::npos);
    return {out,size_t(m)};
}

void objects(Cursor in,State& state) {
    state.objects=in.number();
    require(state.objects && state.objects<=65535);
    std::vector<bool> used(65536);
    for (unsigned i=0;i<state.objects;++i) {
        Cursor spawn=in.take(in.word());
        require(spawn.word()==1);
        auto section=spawn.text();
        spawn.text();
        spawn.take(28);
        unsigned id=spawn.word(), parent=spawn.word();
        require(id!=65535 && !used[id] && !section.empty());
        used[id]=true;
        if (!parent) ++state.inventory[utf8(section)];
        if (!id) {
            require(section=="actor" && parent==65535);
            spawn.take(4);
            require(spawn.word()==129);
            spawn.take(2);
            spawn.take(spawn.word());
            spawn.take(2);
            const auto stateSize=spawn.word();
            require(stateSize==spawn.left+2); // state size includes its length
            state.graph=spawn.word();
        }
        Cursor update=in.take(in.word());
        require(update.word()==0);
    }
    require(used[0] && !in.left);
}
}

namespace {
// The task registry is followed by actor statistics at the end of chunk 9.
// Require a unique, complete parse through that boundary, never isolated IDs
// in the preceding encyclopedia, news or map-marker registries.
std::vector<Quest> quests(Cursor data) {
    std::vector<Quest> found;
    unsigned attempts=0;
    size_t budget=16u<<20;
    while (data.left>=64) {
        Cursor c=data;
        if (data.byte()>32 || !c.p[0] || c.p[1] || c.p[2] || c.p[3] ||
            c.p[4] || c.p[5] || c.p[8] || c.p[9] || c.p[10]<33) continue;
        if (++attempts>4096) return {};
        const auto start=c.left;
        try {
            std::vector<Quest> rows;
            auto strings=[&] {
                auto n=c.number();
                require(n<=1024);
                while (n--) c.text();
            };
            const auto owners=c.number();
            for (unsigned owner=0;owner<owners;++owner) {
                require((c.word()==0)==(owner==0));
                const auto count=c.number();
                require(count<=4096 && (owner || count));
                for (unsigned j=0;j<count;++j) {
                    auto id=c.text();
                    require(!id.empty());
                    c.take(24); // received, finished, deadline
                    auto title=c.text();
                    unsigned objectives=c.number();
                    require(objectives && objectives<=256);
                    for (unsigned i=0;i<objectives;++i) {
                        require(c.number()==i);
                        auto status=c.number();
                        require(status<=2);
                        c.text(); c.text(); c.word();
                        require(c.number()==status && c.byte()<=1);
                        c.text(); c.text(); c.take(16); c.text();
                        for (int k=0;k<4;++k) strings();
                        unsigned script=c.byte();
                        require(script<=1);
                        if (script) for (int k=0;k<4;++k) strings();
                        if (!owner && !i) rows.push_back({id,title,status});
                    }
                }
            }
            const auto active=c.text();
            c.word();
            require(active.empty() || std::any_of(rows.begin(),rows.end(),
                [&](const Quest& q){return q.id==active;}));
            const auto stats=c.number();
            require(stats<=1);
            if (stats) {
                require(!c.word());
                auto sections=c.number();
                require(sections<=256);
                while (sections--) {
                    auto entries=c.number();
                    require(entries<=65535);
                    while (entries--) { c.text(); c.take(8); c.text(); }
                    c.text();
                }
            }
            require(!c.left);
            if (!found.empty()) return {};
            found=std::move(rows);
        } catch (const Invalid&) {}
        if (start-c.left>budget) return {};
        budget-=start-c.left;
    }
    return found;
}
}

State decode(const Bytes& bytes,bool includeQuests) {
    try {
        Cursor in{bytes.data(),bytes.size()};
        require(bytes.size()<=limit && in.number()==0xffffffff && in.number()==16);
        const auto size=in.number();
        auto data=expand(in,size);
        Cursor stream{data.data(),data.size()};
        std::map<unsigned,Cursor> chunks;
        while (stream.left) {
            auto id=stream.number();
            require(chunks.size()<64 && chunks.emplace(id,stream.take(stream.number())).second);
        }
        for (unsigned id:{0,1,2,5,9,10}) require(chunks.count(id) && chunks.at(id).left);
        require(chunks[0].number()==16);
        State result;
        objects(chunks[2],result);
        auto info=chunks[9];
        const auto owners=info.number();
        // A start-of-game save can precede creation of any info registry.
        if (owners) require(info.word()==0);
        auto count=owners ? info.number() : 0;
        require(count<=65535);
        for (unsigned i=0;i<count;++i) {
            require(result.flags.insert(utf8(info.text())).second);
            info.take(8);
        }
        if (includeQuests && owners) result.quests=quests(info);
        auto clock=chunks[5];
        uint64_t ms=clock.number();
        ms|=uint64_t(clock.number())<<32;
        constexpr uint64_t epoch=584388ull*86400000;
        require(ms>=epoch && ms<epoch+15778500000000ull);
        uint64_t ticks=(ms-epoch)*10000;
        FILETIME ft{DWORD(ticks),DWORD(ticks>>32)};
        SYSTEMTIME date{};
        require(FileTimeToSystemTime(&ft,&date)!=0);
        char text[32];
        std::snprintf(text,sizeof text,"%04u-%02u-%02u %02u:%02u",date.wYear,date.wMonth,
                      date.wDay,date.wHour,date.wMinute);
        result.time=text;
        result.digest=hash(bytes);
        return result;
    } catch (const Invalid&) { return {}; }
}

namespace {
namespace fs=std::filesystem;
constexpr uint32_t name_file_limit=8u<<20;
constexpr uint32_t name_index_limit=64u<<20;

struct ArchiveInvalid {};
void archive_require(bool ok) { if (!ok) throw ArchiveInvalid{}; }

uint32_t little32(const unsigned char* p) {
    return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
}
uint16_t little16(const unsigned char* p) { return uint16_t(p[0])|uint16_t(p[1]<<8); }

bool read_range(const fs::path& path,uint64_t offset,uint32_t length,uint32_t maximum,Bytes& bytes) {
    bytes.clear();
    if (!length || length>maximum) return false;
    HANDLE h=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if (h==INVALID_HANDLE_VALUE) return false;
    struct Close { HANDLE h; ~Close(){ CloseHandle(h); } } close{h};
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h)!=FILE_TYPE_DISK || !GetFileInformationByHandle(h,&info) ||
        (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    const uint64_t fileSize=(uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    if (offset>fileSize || length>fileSize-offset) return false;
    LARGE_INTEGER at{};
    at.QuadPart=static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h,at,nullptr,FILE_BEGIN)) return false;
    bytes.resize(length);
    DWORD got=0;
    if (!ReadFile(h,bytes.data(),length,&got,nullptr) || got!=length) {
        bytes.clear();
        return false;
    }
    return true;
}

uint32_t random_byte(uint32_t& seed) {
    seed=0x08088405u*seed+1;
    return seed>>24;
}

Bytes decrypt_index(const Bytes& encrypted) {
    uint32_t seed=20091958;
    std::array<unsigned char,256> table{},inverse{};
    for (unsigned i=0;i<table.size();++i) table[i]=static_cast<unsigned char>(i);
    for (int i=0;i<2048;++i) {
        unsigned j=random_byte(seed),k=random_byte(seed);
        while (k==j) k=random_byte(seed);
        std::swap(table[j],table[k]);
    }
    for (unsigned i=0;i<table.size();++i) inverse[table[i]]=static_cast<unsigned char>(i);
    seed=20031955;
    Bytes result(encrypted.size());
    for (size_t i=0;i<encrypted.size();++i)
        result[i]=inverse[encrypted[i]^random_byte(seed)];
    return result;
}

struct ArchiveBits {
    const unsigned char* data;
    size_t size,position=0;
    unsigned read(unsigned count) {
        archive_require(count<=32 && position<=size*8 && count<=size*8-position);
        unsigned value=0;
        for (unsigned i=0;i<count;++i,++position)
            value=(value<<1)|((data[position/8]>>(7-position%8))&1);
        return value;
    }
};

Bytes decompress_index(const Bytes& encoded) {
    archive_require(encoded.size()>=4);
    const unsigned size=little32(encoded.data());
    archive_require(size && size<=name_index_limit);
    ArchiveBits bits{encoded.data()+4,encoded.size()-4};
    constexpr int n=4096,f=60,nc=314,t=627,root=626;
    std::array<int,t+1> freq{};
    std::array<int,t> son{};
    std::array<int,t+nc+1> parent{};
    for (int i=0;i<nc;++i) {
        freq[i]=1;
        son[i]=i+t;
        parent[i+t]=i;
    }
    int i=0;
    for (int j=nc;j<t;++j,i+=2) {
        freq[j]=freq[i]+freq[i+1];
        son[j]=i;
        parent[i]=parent[i+1]=j;
    }
    freq[t]=0xffff;
    parent[root]=0;
    auto reconst=[&] {
        int j=0;
        for (int k=0;k<t;++k) if (son[k]>=t) {
            freq[j]=(freq[k]+1)/2;
            son[j]=son[k];
            ++j;
        }
        for (j=nc;j<t;++j) {
            i=(j-nc)*2;
            const int value=freq[i]+freq[i+1];
            int k=j-1;
            while (k>=0 && value<freq[k]) --k;
            archive_require(k>=0);
            ++k;
            for (int m=j;m>k;--m) { freq[m]=freq[m-1]; son[m]=son[m-1]; }
            freq[k]=value;
            son[k]=i;
        }
        for (int k=0;k<t;++k) {
            const int child=son[k];
            parent[child]=k;
            if (child<t) parent[child+1]=k;
        }
    };
    auto update=[&](int c) {
        if (freq[root]==0x4000) reconst();
        archive_require(c>=0 && c<nc);
        c=parent[c+t];
        while (true) {
            archive_require(c>=0 && c<t);
            ++freq[c];
            const int k=freq[c];
            int l=c+1;
            if (k>freq[l]) {
                ++l;
                while (l<=t && k>freq[l]) ++l;
                archive_require(l<=t);
                --l;
                freq[c]=freq[l];
                freq[l]=k;
                const int left=son[c];
                parent[left]=l;
                if (left<t) parent[left+1]=l;
                const int right=son[l];
                son[l]=left;
                parent[right]=c;
                if (right<t) parent[right+1]=c;
                son[c]=right;
                c=l;
            }
            c=parent[c];
            if (!c) break;
        }
    };
    std::array<int,256> distanceCode{},distanceLength{};
    std::array<int,64> lengths{},codes{};
    int p=0;
    lengths[p++]=3;
    for (int k=0;k<3;++k) lengths[p++]=4;
    for (int k=0;k<8;++k) lengths[p++]=5;
    for (int k=0;k<12;++k) lengths[p++]=6;
    for (int k=0;k<24;++k) lengths[p++]=7;
    for (int k=0;k<16;++k) lengths[p++]=8;
    p=0; codes[p++]=0;
    for (int k=0x20;k<0x50;k+=0x10) codes[p++]=k;
    for (int k=0x50;k<0x90;k+=8) codes[p++]=k;
    for (int k=0x90;k<0xc0;k+=4) codes[p++]=k;
    for (int k=0xc0;k<0xf0;k+=2) codes[p++]=k;
    for (int k=0xf0;k<0x100;++k) codes[p++]=k;
    for (int value=0;value<64;++value)
        for (int j=codes[value];j<codes[value]+(1<<(8-lengths[value]));++j) {
            distanceCode[j]=value;
            distanceLength[j]=lengths[value];
        }
    std::array<unsigned char,n> ring{};
    ring.fill(' ');
    for (int k=n-f;k<n;++k) ring[k]=0;
    int r=n-f;
    Bytes output;
    output.reserve(size);
    while (output.size()<size) {
        int c=son[root];
        while (c<t) c=son[c+bits.read(1)];
        c-=t;
        update(c);
        if (c<256) {
            output.push_back(static_cast<unsigned char>(c));
            ring[r]=static_cast<unsigned char>(c);
            r=(r+1)&(n-1);
        } else {
            const unsigned b=bits.read(8);
            int position=distanceCode[b]<<6;
            unsigned value=b;
            for (int k=0;k<distanceLength[b]-2;++k) value=(value<<1)|bits.read(1);
            position|=value&63;
            const int start=(r-position-1)&(n-1);
            for (int k=0;k<c-253;++k) {
                const auto byte=ring[(start+k)&(n-1)];
                archive_require(output.size()<size);
                output.push_back(byte);
                ring[r]=byte;
                r=(r+1)&(n-1);
            }
        }
    }
    return output;
}

std::string lower_ascii(std::string value) {
    for (char& c:value) if (c>='A'&&c<='Z') c=static_cast<char>(c+('a'-'A'));
    return value;
}
std::string trim(std::string value) {
    const auto first=value.find_first_not_of(" \t\r\n");
    if (first==std::string::npos) return {};
    const auto last=value.find_last_not_of(" \t\r\n");
    return value.substr(first,last-first+1);
}
std::string fold_path(std::string value) {
    std::replace(value.begin(),value.end(),'/','\\');
    return lower_ascii(std::move(value));
}
bool useful_resource(const std::string& path) {
    if (path.compare(0,7,"config\\")!=0 || path.find('\0')!=std::string::npos ||
        path.find(':')!=std::string::npos || path.find("..")!=std::string::npos) return false;
    const auto ext=path.rfind('.');
    if (ext==std::string::npos) return false;
    return path.compare(ext,std::string::npos,".ltx")==0 ||
           (path.compare(0,12,"config\\text\\")==0 &&
            path.compare(ext,std::string::npos,".xml")==0);
}

struct Resource {
    fs::path file;
    uint64_t offset=0;
    uint32_t size=0,stored=0;
    bool archive=false;
};
using Resources=std::map<std::string,Resource>;
struct ArchiveRecord {
    std::string name;
    uint32_t size=0,stored=0,crc=0,offset=0;
};

std::vector<ArchiveRecord> read_archive_index(const fs::path& path) {
    HANDLE h=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    archive_require(h!=INVALID_HANDLE_VALUE);
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER total{};
    const bool valid=GetFileType(h)==FILE_TYPE_DISK && GetFileInformationByHandle(h,&info) &&
        !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
        GetFileSizeEx(h,&total);
    CloseHandle(h);
    archive_require(valid && total.QuadPart>=44);
    Bytes header;
    archive_require(read_range(path,0,36,36,header));
    archive_require(little32(header.data())==0x290 && little32(header.data()+4)==20 &&
                    little32(header.data()+28)==0);
    const uint64_t dataEnd=36ull+little32(header.data()+32);
    archive_require(dataEnd+8<=static_cast<uint64_t>(total.QuadPart));
    Bytes chunk;
    archive_require(read_range(path,dataEnd,8,8,chunk));
    archive_require(little32(chunk.data())==0x80000001);
    const uint32_t indexLength=little32(chunk.data()+4);
    archive_require(indexLength>=4 && indexLength<=name_index_limit &&
                    dataEnd+8ull+indexLength==static_cast<uint64_t>(total.QuadPart));
    Bytes encrypted;
    archive_require(read_range(path,dataEnd+8,indexLength,name_index_limit,encrypted));
    const auto decoded=decompress_index(decrypt_index(encrypted));
    std::vector<ArchiveRecord> records;
    size_t pos=0;
    while (pos<decoded.size()) {
        archive_require(decoded.size()-pos>=2);
        const uint16_t length=little16(decoded.data()+pos);
        pos+=2;
        archive_require(length>16 && length<1024 && length<=decoded.size()-pos);
        ArchiveRecord record;
        record.size=little32(decoded.data()+pos);
        record.stored=little32(decoded.data()+pos+4);
        record.crc=little32(decoded.data()+pos+8);
        const size_t nameLength=length-16;
        archive_require(nameLength && !memchr(decoded.data()+pos+12,0,nameLength));
        record.name.assign(reinterpret_cast<const char*>(decoded.data()+pos+12),nameLength);
        record.offset=little32(decoded.data()+pos+length-4);
        pos+=length;
        std::replace(record.name.begin(),record.name.end(),'/','\\');
        if (record.name.back()=='\\') {
            archive_require(!record.size && !record.stored && !record.offset);
            continue;
        }
        const uint64_t end=uint64_t(record.offset)+record.stored;
        archive_require(record.offset>=36 && end<=dataEnd);
        records.push_back(std::move(record));
    }
    return records;
}

bool reparse_or_missing(const fs::path& path,DWORD* attributes=nullptr) {
    const DWORD value=GetFileAttributesW(path.c_str());
    if (attributes) *attributes=value;
    return value==INVALID_FILE_ATTRIBUTES || (value&FILE_ATTRIBUTE_REPARSE_POINT)!=0;
}

bool is_regular_plain_file(const fs::path& path) {
    DWORD attributes=0;
    return !reparse_or_missing(path,&attributes) && !(attributes&FILE_ATTRIBUTE_DIRECTORY);
}

std::string filename_lower(const fs::path& path) {
    return lower_ascii(path.filename().u8string());
}

void add_archive(const fs::path& path,Resources& files) {
    try {
        for (const auto& record:read_archive_index(path)) {
            const auto key=fold_path(record.name);
            if (useful_resource(key))
                files[key]={path,record.offset,record.size,record.stored,true};
        }
    } catch (const ArchiveInvalid&) {}
}

void add_archives(const fs::path& root,Resources& files,bool mods) {
    std::error_code ec;
    const auto dir=mods ? root/"mods" : root;
    if (reparse_or_missing(dir) || !fs::is_directory(dir,ec) || ec) return;
    std::vector<fs::path> paths;
    for (fs::directory_iterator it(dir,ec),end;!ec&&it!=end;it.increment(ec)) {
        const auto& path=it->path();
        const auto name=filename_lower(path);
        const bool candidate=mods ? name.find(".xdb")!=std::string::npos :
                                    name.find(".db")!=std::string::npos;
        if (candidate && is_regular_plain_file(path)) paths.push_back(path);
    }
    std::sort(paths.begin(),paths.end(),[](const fs::path& a,const fs::path& b) {
        const auto left=filename_lower(a),right=filename_lower(b);
        return left!=right ? left<right : a.filename().u8string()<b.filename().u8string();
    });
    for (const auto& path:paths) add_archive(path,files);
}

void add_loose_config(const fs::path& root,Resources& files) {
    const auto config=root/"gamedata"/"config";
    if (reparse_or_missing(config) || !fs::is_directory(config)) return;
    std::error_code ec;
    std::vector<fs::path> paths;
    for (fs::recursive_directory_iterator it(config,fs::directory_options::skip_permission_denied,ec),end;
         !ec&&it!=end;it.increment(ec)) {
        const auto path=it->path();
        DWORD attributes=0;
        if (reparse_or_missing(path,&attributes)) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            ec.clear();
            continue;
        }
        if (attributes&FILE_ATTRIBUTE_DIRECTORY) continue;
        if (it->is_regular_file(ec)) paths.push_back(path);
        ec.clear();
    }
    std::sort(paths.begin(),paths.end(),[](const fs::path& a,const fs::path& b) {
        const auto left=lower_ascii(a.u8string()),right=lower_ascii(b.u8string());
        return left!=right ? left<right : a.u8string()<b.u8string();
    });
    for (const auto& path:paths) {
        auto relative=path.lexically_relative(config).u8string();
        const auto key=fold_path("config\\"+relative);
        if (useful_resource(key))
            files[key]={path,0,0,0,false};
    }
}

Bytes read_resource(const Resource& resource) {
    if (resource.archive) {
        if (resource.size!=resource.stored) return {};
        Bytes bytes;
        return read_range(resource.file,resource.offset,resource.size,name_file_limit,bytes) ?
            std::move(bytes) : Bytes{};
    }
    return read_file(resource.file,name_file_limit,0,nullptr);
}

std::string bytes_to_utf8(const Bytes& bytes) {
    if (bytes.empty() || bytes.size()>name_file_limit) return {};
    const char* data=reinterpret_cast<const char*>(bytes.data());
    int length=static_cast<int>(bytes.size());
    UINT codepage=1251;
    if (length>=3 && static_cast<unsigned char>(data[0])==0xef &&
        static_cast<unsigned char>(data[1])==0xbb && static_cast<unsigned char>(data[2])==0xbf) {
        data+=3; length-=3; codepage=CP_UTF8;
    } else {
        std::string prefix(data,std::min<int>(length,128));
        prefix=lower_ascii(std::move(prefix));
        if (prefix.find("utf-8")!=std::string::npos) codepage=CP_UTF8;
    }
    int wideCount=MultiByteToWideChar(codepage,0,data,length,nullptr,0);
    if (!wideCount) return {};
    std::wstring wide(wideCount,L'\0');
    if (MultiByteToWideChar(codepage,0,data,length,wide.data(),wideCount)!=wideCount) return {};
    int utf8Count=WideCharToMultiByte(CP_UTF8,0,wide.data(),wideCount,nullptr,0,nullptr,nullptr);
    if (utf8Count<=0) return {};
    std::string result(utf8Count,'\0');
    if (WideCharToMultiByte(CP_UTF8,0,wide.data(),wideCount,result.data(),utf8Count,nullptr,nullptr)!=utf8Count)
        return {};
    return result;
}

std::string ltx_trim(std::string value) {
    value=trim(std::move(value));
    if (value.size()>=2 && value.front()=='"' && value.back()=='"')
        value=trim(value.substr(1,value.size()-2));
    return value;
}
std::vector<std::string> split_parents(const std::string& value) {
    std::vector<std::string> parents;
    size_t start=0;
    while (start<=value.size()) {
        const auto comma=value.find(',',start);
        auto parent=lower_ascii(trim(value.substr(start,comma==std::string::npos ?
            std::string::npos : comma-start)));
        if (!parent.empty()) parents.push_back(std::move(parent));
        if (comma==std::string::npos) break;
        start=comma+1;
    }
    return parents;
}
struct ItemSection {
    std::vector<std::string> parents,inventoryNames;
    bool defined=false,ambiguous=false;
};
using ItemSections=std::map<std::string,ItemSection>;

void parse_ltx(const Bytes& bytes,ItemSections& sections) {
    if (bytes.empty()) return;
    std::string text(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    if (text.compare(0,3,"\xef\xbb\xbf")==0) text.erase(0,3);
    std::string current;
    size_t start=0;
    while (start<=text.size()) {
        const auto end=text.find('\n',start);
        auto line=text.substr(start,end==std::string::npos?std::string::npos:end-start);
        if (!line.empty()&&line.back()=='\r') line.pop_back();
        const auto comment=line.find(';');
        if (comment!=std::string::npos) line.erase(comment);
        line=trim(std::move(line));
        if (line.size()>=2 && line.front()=='[') {
            const auto close=line.find(']');
            if (close!=std::string::npos) {
                current=lower_ascii(trim(line.substr(1,close-1)));
                if (current.empty()) current.clear();
                else {
                    std::vector<std::string> parents;
                    const auto colon=line.find(':',close+1);
                    if (colon!=std::string::npos) parents=split_parents(line.substr(colon+1));
                    auto& section=sections[current];
                    if (section.defined && section.parents!=parents) section.ambiguous=true;
                    else section.parents=std::move(parents);
                    section.defined=true;
                }
            } else current.clear();
        } else if (!current.empty()) {
            const auto equals=line.find('=');
            if (equals!=std::string::npos && lower_ascii(trim(line.substr(0,equals)))=="inv_name") {
                auto name=ltx_trim(line.substr(equals+1));
                if (!name.empty()) sections[current].inventoryNames.push_back(std::move(name));
            }
        }
        if (end==std::string::npos) break;
        start=end+1;
    }
}

void append_codepoint(std::string& out,uint32_t codepoint) {
    if (codepoint>0x10ffff || (codepoint>=0xd800&&codepoint<=0xdfff)) return;
    if (codepoint<0x80) out.push_back(static_cast<char>(codepoint));
    else if (codepoint<0x800) {
        out.push_back(static_cast<char>(0xc0|(codepoint>>6)));
        out.push_back(static_cast<char>(0x80|(codepoint&0x3f)));
    } else if (codepoint<0x10000) {
        out.push_back(static_cast<char>(0xe0|(codepoint>>12)));
        out.push_back(static_cast<char>(0x80|((codepoint>>6)&0x3f)));
        out.push_back(static_cast<char>(0x80|(codepoint&0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0|(codepoint>>18)));
        out.push_back(static_cast<char>(0x80|((codepoint>>12)&0x3f)));
        out.push_back(static_cast<char>(0x80|((codepoint>>6)&0x3f)));
        out.push_back(static_cast<char>(0x80|(codepoint&0x3f)));
    }
}
std::string xml_entities(std::string value) {
    std::string out;
    for (size_t i=0;i<value.size();) {
        if (value[i]!='&') { out.push_back(value[i++]); continue; }
        const auto end=value.find(';',i+1);
        if (end==std::string::npos || end-i>16) { out.push_back(value[i++]); continue; }
        const auto entity=value.substr(i+1,end-i-1);
        if (entity=="amp") out.push_back('&');
        else if (entity=="lt") out.push_back('<');
        else if (entity=="gt") out.push_back('>');
        else if (entity=="quot") out.push_back('"');
        else if (entity=="apos") out.push_back('\'');
        else if (entity.size()>1 && entity[0]=='#') {
            uint32_t codepoint=0;
            size_t j=1;
            unsigned base=10;
            if (j<entity.size() && (entity[j]=='x'||entity[j]=='X')) { ++j; base=16; }
            bool valid=j<entity.size();
            for (;valid&&j<entity.size();++j) {
                const char c=entity[j];
                unsigned digit=c>='0'&&c<='9'?unsigned(c-'0'):
                    c>='a'&&c<='f'?unsigned(c-'a'+10):
                    c>='A'&&c<='F'?unsigned(c-'A'+10):base;
                if (digit>=base || codepoint>(0x10ffff-digit)/base) valid=false;
                else codepoint=codepoint*base+digit;
            }
            if (valid) append_codepoint(out,codepoint);
            else out.append(value,i,end-i+1);
        } else out.append(value,i,end-i+1);
        i=end+1;
    }
    return out;
}
std::string xml_attribute(const std::string& tag,const char* name) {
    size_t pos=0;
    while ((pos=tag.find(name,pos))!=std::string::npos) {
        if (pos && (std::isalnum(static_cast<unsigned char>(tag[pos-1]))||tag[pos-1]=='_'||tag[pos-1]=='-')) {
            pos+=std::strlen(name); continue;
        }
        size_t at=pos+std::strlen(name);
        while (at<tag.size()&&std::isspace(static_cast<unsigned char>(tag[at]))) ++at;
        if (at>=tag.size()||tag[at++]!='=') { pos+=std::strlen(name); continue; }
        while (at<tag.size()&&std::isspace(static_cast<unsigned char>(tag[at]))) ++at;
        if (at>=tag.size()||(tag[at]!='"'&&tag[at]!='\'')) return {};
        const char quote=tag[at++];
        const auto end=tag.find(quote,at);
        if (end==std::string::npos) return {};
        return xml_entities(tag.substr(at,end-at));
    }
    return {};
}
using Translations=std::map<std::string,std::map<std::string,std::set<std::string>>>;
void parse_xml(const Bytes& bytes,Translations& strings) {
    const auto text=bytes_to_utf8(bytes);
    if (text.empty()) return;
    static const char* languages[]={"rus","eng","ukr","fra","pln"};
    size_t pos=0;
    while ((pos=text.find("<string",pos))!=std::string::npos) {
        const auto boundary=pos+7;
        if (boundary<text.size()&&!std::isspace(static_cast<unsigned char>(text[boundary]))&&
            text[boundary]!='>') { pos=boundary; continue; }
        const auto openEnd=text.find('>',boundary);
        if (openEnd==std::string::npos) break;
        const auto close=text.find("</string>",openEnd+1);
        if (close==std::string::npos) break;
        const auto id=xml_attribute(text.substr(pos,openEnd-pos+1),"id");
        if (!id.empty()) {
            for (const auto* language:languages) {
                const std::string open="<"+std::string(language)+">";
                const std::string endTag="</"+std::string(language)+">";
                const auto valueOpen=text.find(open,openEnd+1);
                if (valueOpen==std::string::npos||valueOpen>=close) continue;
                const auto valueStart=valueOpen+open.size();
                const auto valueEnd=text.find(endTag,valueStart);
                if (valueEnd==std::string::npos||valueEnd>=close) continue;
                auto value=xml_entities(text.substr(valueStart,valueEnd-valueStart));
                for (char& c:value) if (static_cast<unsigned char>(c)<0x20) c=' ';
                value=trim(std::move(value));
                if (!value.empty()&&value.size()<=1024)
                    strings[id][language].insert(std::move(value));
            }
        }
        pos=close+9;
    }
}

std::string language_value(const std::string& line,const std::string& key) {
    auto content=trim(line);
    if (content.size()<key.size()||lower_ascii(content.substr(0,key.size()))!=key||
        (content.size()>key.size()&&!std::isspace(static_cast<unsigned char>(content[key.size()]))&&
         content[key.size()]!='=')) return {};
    content=trim(content.substr(key.size()));
    if (!content.empty()&&content.front()=='=') content=trim(content.substr(1));
    const auto end=content.find_first_of(" \t\r\n;");
    return lower_ascii(content.substr(0,end));
}
std::string default_language(const Resources& files) {
    const auto found=files.find("config\\languages.ltx");
    if (found==files.end()) return "rus";
    const auto bytes=read_resource(found->second);
    const std::string text(bytes.begin(),bytes.end());
    bool defaults=false;
    size_t start=0;
    while (start<=text.size()) {
        const auto end=text.find('\n',start);
        auto line=trim(text.substr(start,end==std::string::npos?std::string::npos:end-start));
        if (!line.empty()&&line.back()=='\r') line.pop_back();
        const auto comment=line.find(';');
        if (comment!=std::string::npos) line.erase(comment);
        line=trim(std::move(line));
        if (!line.empty()&&line.front()=='['&&line.back()==']')
            defaults=lower_ascii(trim(line.substr(1,line.size()-2)))=="language_default";
        else if (!line.empty()&&defaults) {
            const auto equals=line.find('=');
            if (equals!=std::string::npos&&lower_ascii(trim(line.substr(0,equals)))=="default") {
                auto value=lower_ascii(trim(line.substr(equals+1)));
                if (value.size()>=3) return value.substr(0,3);
            }
        }
        if (end==std::string::npos) break;
        start=end+1;
    }
    return "rus";
}
std::string user_language(const fs::path& root) {
    std::error_code ec;
    const auto path=root/"userdata"/"user.ltx";
    const auto length=fs::file_size(path,ec);
    if (ec||!length||length>(1u<<20)) return {};
    Bytes bytes;
    if (!read_range(path,0,static_cast<uint32_t>(length),1u<<20,bytes)) return {};
    const std::string text(bytes.begin(),bytes.end());
    size_t start=0;
    while (start<=text.size()) {
        const auto end=text.find('\n',start);
        auto line=text.substr(start,end==std::string::npos?std::string::npos:end-start);
        const auto comment=line.find(';');
        if (comment!=std::string::npos) line.erase(comment);
        auto value=language_value(line,"g_lang");
        if (value.empty()) value=language_value(line,"language");
        if (!value.empty()&&value.size()>=3) return value.substr(0,3);
        if (end==std::string::npos) break;
        start=end+1;
    }
    return {};
}

std::optional<std::string> resolve_item_name(
    const std::string& section,const ItemSections& sections,std::set<std::string>& visited,unsigned depth=0) {
    if (depth>32||!visited.insert(section).second) return {};
    const auto found=sections.find(section);
    if (found==sections.end()||found->second.ambiguous) return {};
    const auto& def=found->second;
    std::set<std::string> names(def.inventoryNames.begin(),def.inventoryNames.end());
    if (!names.empty()) return names.size()==1?std::optional<std::string>(*names.begin()):std::nullopt;
    if (def.parents.empty()) return {};
    std::optional<std::string> inherited;
    for (const auto& parent:def.parents) {
        auto branch=visited;
        auto value=resolve_item_name(parent,sections,branch,depth+1);
        if (!value || (inherited&&*inherited!=*value)) return {};
        inherited=std::move(value);
    }
    return inherited;
}

struct NameCatalog {
    std::map<std::string,std::string> items,titles;
};
NameCatalog build_name_catalog(const fs::path& root) {
    Resources files;
    add_archives(root,files,false);
    add_loose_config(root,files);
    add_archives(root,files,true);
    const auto fallbackLanguage=default_language(files);
    auto language=user_language(root);
    if (language!="rus"&&language!="eng"&&language!="ukr"&&language!="fra"&&language!="pln")
        language=fallbackLanguage;
    ItemSections sections;
    Translations translations;
    for (const auto& [path,resource]:files) {
        auto bytes=read_resource(resource);
        if (bytes.empty()) continue;
        if (path.size()>=4&&path.compare(path.size()-4,4,".ltx")==0) parse_ltx(bytes,sections);
        else if (path.compare(0,12,"config\\text\\")==0&&path.size()>=4&&
                 path.compare(path.size()-4,4,".xml")==0) parse_xml(bytes,translations);
    }
    NameCatalog result;
    for (const auto& [key,byLanguage]:translations) {
        auto values=byLanguage.find(language);
        if (values==byLanguage.end()||values->second.size()!=1)
            values=byLanguage.find(fallbackLanguage);
        if (values==byLanguage.end()||values->second.size()!=1)
            values=byLanguage.find("eng");
        if (values==byLanguage.end()||values->second.size()!=1)
            values=byLanguage.find("rus");
        if (values==byLanguage.end()||values->second.size()!=1) continue;
        const auto& title=*values->second.begin();
        if (!title.empty()) {
            result.titles[key]=title;
            result.items[lower_ascii(key)]=title;
        }
    }
    for (const auto& [section,definition]:sections) {
        std::set<std::string> visited;
        auto key=resolve_item_name(section,sections,visited);
        if (!key) continue;
        const auto title=result.titles.find(*key);
        if (title!=result.titles.end()) result.items[section]=title->second;
    }
    return result;
}
std::shared_ptr<const NameCatalog> name_catalog_for(const fs::path& root) {
    static std::mutex mutex;
    static fs::path cachedRoot;
    static std::shared_ptr<const NameCatalog> cache;
    std::lock_guard<std::mutex> lock(mutex);
    if (!cache||root!=cachedRoot) {
        try { cache=std::make_shared<NameCatalog>(build_name_catalog(root)); }
        catch (...) { cache=std::make_shared<NameCatalog>(); }
        cachedRoot=root;
    }
    return cache;
}
}

std::map<std::string,std::string> localized_items(const std::filesystem::path& gameRoot,
                                                  const std::set<std::string>& sections) {
    const auto catalog=name_catalog_for(gameRoot.lexically_normal());
    std::map<std::string,std::string> result;
    for (const auto& section:sections) {
        const auto found=catalog->items.find(lower_ascii(section));
        if (found!=catalog->items.end()) result.emplace(section,found->second);
    }
    return result;
}

std::map<std::string,std::string> localized_titles(const std::filesystem::path& gameRoot,
                                                   const std::set<std::string>& keys) {
    const auto catalog=name_catalog_for(gameRoot.lexically_normal());
    std::map<std::string,std::string> result;
    for (const auto& key:keys) {
        const auto found=catalog->titles.find(key);
        if (found!=catalog->titles.end()) result.emplace(key,found->second);
    }
    return result;
}
}
