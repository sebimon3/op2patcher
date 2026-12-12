#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <string>
#include <string_view>
#include <cstring>

namespace quickload::shadow {
using State = void*;
using Compile = int(*)(State,const char*,size_t,const char*);
struct Api {
    Compile compile{};
    int (*top)(State);
    void (*restore)(State,int);
    int (*space)(State,int);
    void (*closure)(State,int(*)(State),int);
    void (*push)(State,ptrdiff_t);
    ptrdiff_t (*integer)(State,int);
    int (*call)(State,int,int,int);
    int (*type)(State,int);

    template<class T> static bool bind(HMODULE dll, T& fn, const char* name) {
        fn = reinterpret_cast<T>(GetProcAddress(dll,name));
        return fn != nullptr;
    }
    bool init(HMODULE dll, Compile imported) {
        return dll && bind(dll,compile,"luaL_loadbuffer") && compile == imported &&
            bind(dll,top,"lua_gettop") && bind(dll,restore,"lua_settop") &&
            bind(dll,space,"lua_checkstack") && bind(dll,closure,"lua_pushcclosure") &&
            bind(dll,push,"lua_pushinteger") && bind(dll,integer,"lua_tointeger") &&
            bind(dll,call,"lua_pcall") && bind(dll,type,"lua_type");
    }
};
inline Api api{};
// Private read-only observer surface. Only the game thread writes counters.
enum Metric { PacketScript, KeepScript, Rejected, CompileFailed, Loads, Registrations,
              Eligible, StateMatch, StateMismatch, UpdateMatch, UpdateMismatch,
              Unsupported, KeepCalls, KeepHits, KeepMismatch, BonePackets, BoneMatches,
              StalkerFailure, MonsterFailure, RestartKeep, ClientKeep, Applied, SchemaHits,
              NormalizedHits, PhaseSkips, EndSkips, FinalSkips, BeginTicks, TextureChecks,
              TextureReuses, TextureFailures, TextureCheckTicks, FirstClientTicks, SecondClientTicks,
              BetweenClientTicks, ClientToFinalTicks, HintMatches, HintMisses, ScanTicks, Metrics };
#ifdef OP2_QUICKLOAD_SHADOW
inline unsigned long long ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
extern "C" __declspec(dllexport) unsigned long long QuickloadShadow[Metrics];
unsigned long long QuickloadShadow[Metrics]{};
inline void count(Metric metric) { ++QuickloadShadow[metric]; }
#else
inline void count(Metric) {}
#endif
inline thread_local unsigned epoch;
inline thread_local bool registering;
inline thread_local unsigned keepEpoch;
inline thread_local bool clientKeep;
inline int keep_gate(State vm) {
    if (!keepEpoch) return 0;
    if (!api.top(vm)) {
        api.push(vm,keepEpoch);
        return 1;
    }
#ifdef OP2_QUICKLOAD_SHADOW
    const auto metric = api.integer(vm,1);
    if (metric >= KeepCalls && metric <= KeepMismatch) {
        ++QuickloadShadow[metric];
        if (metric == KeepCalls) ++QuickloadShadow[clientKeep ? ClientKeep : RestartKeep];
    }
#endif
    return 0;
}
inline int gate(State vm) {
    if (!registering || !epoch) return 0;
    if (api.top(vm)) {
#ifdef OP2_QUICKLOAD_SHADOW
        const auto metric = api.integer(vm,1);
        if ((metric >= Eligible && metric <= Unsupported) ||
            (metric >= BonePackets && metric <= MonsterFailure) ||
            metric == Applied || metric == SchemaHits || metric == NormalizedHits) ++QuickloadShadow[metric];
#endif
        return 0;
    }
    api.push(vm,epoch);
    return 1;
}

inline bool pinned(std::string_view bytes, const char* expected) {
    BCRYPT_ALG_HANDLE alg{};
    if (BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return false;
    UCHAR digest[32]{};
    const auto status = BCryptHash(alg,nullptr,0,reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                                   static_cast<ULONG>(bytes.size()),digest,sizeof(digest));
    BCryptCloseAlgorithmProvider(alg,0);
    if (status<0) return false;
    constexpr char hex[] = "0123456789ABCDEF";
    for (auto b : digest)
        if (*expected++ != hex[b>>4] || *expected++ != hex[b&15]) return false;
    return true;
}

#if !defined(OP2_QUICKLOAD_SHADOW) || defined(OP2_QUICKLOAD_SCRIPT_TRIAL)
inline constexpr char keep[] = R"lua(
local ql_find, ql_epoch, ql_cache, ql_size = string.find
function actor_items_keep(section)
    local e = ql_gate()
    if not e or type(section) ~= "string" or #section > 256 or string.find ~= ql_find then
        return ql_stock_keep(section)
    end
    ql_gate(12)
    if e ~= ql_epoch then ql_epoch, ql_cache, ql_size = e, {}, 0 end
    local answer = ql_cache[section]
    if answer ~= nil then ql_gate(13) return answer end
    answer = ql_stock_keep(section)
    if ql_size < 4096 then ql_cache[section], ql_size = answer, ql_size + 1 end
    return answer
end
)lua";
#else
inline constexpr char keep[] = R"lua(
local ql_find, ql_epoch, ql_cache, ql_size = string.find
function actor_items_keep(section)
    local answer = ql_stock_keep(section)
    local e = ql_gate()
    if e and type(section) == "string" and #section <= 256 and string.find == ql_find then
        ql_gate(12)
        if e ~= ql_epoch then ql_epoch, ql_cache, ql_size = e, {}, 0 end
        if ql_cache[section] ~= nil then
            ql_gate(13)
            if ql_cache[section] ~= answer then ql_gate(14) end
        elseif ql_size < 4096 then
            ql_cache[section], ql_size = answer, ql_size + 1
        end
    end
    return answer
end
)lua";
#endif

// The pool never owns an attached schema. A checkout is removed before
// calling any script code, including recursive registration callbacks.
inline constexpr char packets[] = R"lua(
local ql_token = {}
local ql_epoch,ql_pool,ql_cd,ql_budget
local ql_reader,ql_writer
local function ql_acquire(q)
    local e = ql_gate()
    if not e then return this.get(q.obj) end
    if e ~= ql_epoch then
        ql_epoch,ql_pool,ql_cd,ql_budget = e,{},{},1048576
        ql_reader,ql_writer = _r_cd,_w_cd
    end
    local class = this.get_net_class(q.obj:clsid())
    if not class or (class ~= this.net_se_stalker and class ~= this.net_se_monster) then
        return this.get(q.obj)
    end
    q.class,q.epoch = class,e
    local schema = ql_pool[class]
    if not schema then return this.get(q.obj) end
    ql_pool[class] = nil
    schema.obj = q.obj
    ql_gate(22)
    return schema
end
local function ql_release(q,schema)
    if not q.class or q.epoch ~= ql_epoch or q.epoch ~= ql_gate() then return end
    schema.obj,schema.size,schema.size_upd = nil,nil,nil
    ql_pool[q.class] = schema
end
local function ql_bytes(p)
    local pos, out = p:r_tell(), {}
    p:r_seek(2)
    while not p:r_eof() do out[#out+1] = string.char(p:r_u8()) end
    p:r_seek(pos)
    return table.concat(out)
end
local function ql_normalize(p)
    if not ql_cd or disabled_convert_cd or ql_epoch~=ql_gate() or
       _r_cd~=ql_reader or _w_cd~=ql_writer then
        _w_cd(p,_r_cd(p))
        return
    end
    local raw=p:r_stringZ()
    local text=ql_cd[raw]
    if text then ql_gate(23) p:w_stringZ(text) return end
    -- Run both stock handlers on a miss; hold only their immutable strings.
    local proxy={r_stringZ=function() return raw end,
                 w_stringZ=function(_,s) text=s end}
    _w_cd(proxy,_r_cd(proxy))
    p:w_stringZ(text)
    local cost=#raw+#text+128
    if cost<=ql_budget and ql_epoch==ql_gate() then
        ql_cd[raw],ql_budget=text,ql_budget-cost
    end
end
local function ql_candidate(schema, src)
    local limit = src:w_tell()
    local dst = net_packet()
    dst:w_begin(0)
    local function readable(n) assert(n>=0 and n<=limit-src:r_tell()) end
    local function writable(n) assert(n>=0 and n<=limit-dst:w_tell()) end
    local function copy(n)
        readable(n)
        writable(n)
        for i=1,math.floor(n/4) do dst:w_s32(src:r_s32()) end
        for i=1,n%4 do dst:w_u8(src:r_u8()) end
    end
    local p = {}
    function p:r_eof() return src:r_tell()==limit end
    function p:r_u8() readable(1) return src:r_u8() end
    function p:r_u16() readable(2) return src:r_u16() end
    function p:r_vec3()
        if not self.bones then self.bones=true ql_gate(15) end
        readable(12)
        return {src:r_s32(),src:r_s32(),src:r_s32()}
    end
    function p:w_vec3(v)
        assert(type(v)=="table" and #v==3)
        writable(12)
        for i=1,3 do dst:w_s32(v[i]) end
    end
    function p:r_bool() local v=self:r_u8() assert(v<=1) return v==1 end
    function p:w_bool(v) assert(type(v)=="boolean") self:w_u8(v and 1 or 0) end
    function p:r_stringZ()
        -- Native string reads assume a terminator. Check it before dispatch.
        local start = src:r_tell()
        local i=start
        while i+4<=limit do
            local word=src:r_s32()
            if word%256==0 or word%65536<256 or word%16777216<65536 or
               word%4294967296<16777216 then
                src:r_seek(i)
                break
            end
            i=i+4
        end
        for i=i,limit-1 do
            if src:r_u8()==0 then
                src:r_seek(start)
                local s=src:r_stringZ()
                assert(src:r_tell()==i+1 and #s==i-start)
                return s
            end
        end
        error("unterminated packet string")
    end
    function p:w_u8(v) writable(1) dst:w_u8(v%256) end
    function p:w_u16(v) writable(2) dst:w_u16(v%65536) end
    function p:w_stringZ(v) writable(#v+1) dst:w_stringZ(v) end
    local function z() p:w_stringZ(p:r_stringZ()) end
    local function count()
        readable(4)
        local n=src:r_s32()
        assert(n>=0)
        return n
    end
    local function array(width)
        local n=count()
        writable(4)
        dst:w_s32(n)
        copy(n*width)
    end
    local stalker = schema.name == "se_stalker"
    if stalker then copy(4) z() copy(4) z() copy(12) z() end
    copy(18)
    ql_normalize(p)
    copy(8) z() copy(8) array(2)
    local skip=count()*2
    readable(skip)
    if skip>0 then src:r_seek(src:r_tell()+skip) end
    writable(4)
    dst:w_s32(0)
    copy(10) z() z() copy(3)
    if stalker then array(1) array(1) end
    local bones, data = schema.bases[1].bases[2], {}
    assert(bones.name == "cse_ph_skeleton")
    bones:_read_st_props(data,p)
    bones:_write_st_props(data,p)
    if not stalker then copy(2) end
    schema:_read_st_props(data,p)
    schema:_write_st_props(data,p)
    copy(limit-src:r_tell())
    assert(dst:w_tell()>2 and dst:w_tell()<=limit)
    dst:r_seek(2)
    return dst,p.bones
end
local function ql_stream(schema,st)
    local pos=st:r_tell()
    local ok,dst,bones=pcall(ql_candidate,schema,st)
    st:r_seek(pos)
    if not ok then ql_gate(11) return end
    return dst,bones
end
local function ql_eligible(q,schema,st,up)
    if schema.obj ~= q.obj or not st or not up or schema._mode ~= 3 or
       (schema.name ~= "se_stalker" and schema.name ~= "se_monster") then return end
    local class = this.get_net_class(q.obj:clsid())
    if (schema.name == "se_stalker" and class ~= this.net_se_stalker) or
       (schema.name == "se_monster" and class ~= this.net_se_monster) then return end
    ql_gate(6)
    return true
end
local function ql_capture(q,schema,st,up)
    if not ql_eligible(q,schema,st,up) then return end
    local candidate=ql_acquire(q)
    if candidate.obj~=q.obj or candidate.name~=schema.name or candidate._mode~=3 or candidate.dbg then
        ql_gate(11) return
    end
    local result,bones=ql_stream(candidate,st)
    if not result then ql_gate(schema.name=="se_stalker" and 17 or 18) return end
    ql_release(q,candidate)
    q.bones = bones
    q.state, q.update = ql_bytes(result), ql_bytes(up)
end
local function ql_check(q,kind,p)
    if q and q[kind] then
        local same = q[kind] == ql_bytes(p)
        if same and kind=="state" and q.bones then ql_gate(16) end
        if kind == "state" then ql_gate(same and 7 or 8)
        else ql_gate(same and 9 or 10) end
        q[kind] = nil
    end
end
)lua";

#if !defined(OP2_QUICKLOAD_SHADOW) || defined(OP2_QUICKLOAD_SCRIPT_TRIAL)
inline constexpr char apply[] = R"lua(
local function ql_apply(q,schema,st,up)
    if schema.dbg or not ql_eligible(q,schema,st,up) or st:r_tell()~=2 or up:r_tell()~=2 then return end
    local dst=ql_stream(schema,st)
    if not dst then return end
    -- No retry after the first native readback. The enclosing modify returns
    -- immediately, so no additional set or conversion can run.
    q.obj:STATE_Read(dst,dst:w_tell())
    if up:w_tell()>2 then q.obj:UPDATE_Read(up) end
    amk.convert(q.obj)
    ql_gate(21)
    return true
end
)lua";
#endif

inline bool transform(std::string& text, Metric kind) {
    auto replace = [&](std::string_view key, std::string_view value) {
        auto at = text.find(key);
        if (at == text.npos || text.find(key,at+1)!=text.npos) return false;
        text.replace(at,key.size(),value);
        return true;
    };
    if (kind == KeepScript) {
        if (!replace("function actor_items_keep(section)", "local function ql_stock_keep(section)")) return false;
        auto end = text.find("\nend",text.find("local function ql_stock_keep"));
        if (end == text.npos) return false;
        text.insert(end+4,keep);
        return true;
    }
#if !defined(OP2_QUICKLOAD_SHADOW) || defined(OP2_QUICKLOAD_SCRIPT_TRIAL)
    return replace("function c_net_packet:get(sobj)",std::string(packets)+apply+"function c_net_packet:get(sobj,key,q)") &&
        replace("return this.get(sobj):get()", R"lua(if key~=ql_token or not q then return this.get(sobj):get() end
    local schema=ql_acquire(q)
    local result=schema:get(key,q)
    if result==ql_token then ql_release(q,schema) end
    return result)lua") &&
        replace("local t = self:get(sobj)",R"lua(local q
    local key,value = ...
    if ql_gate() and key == "dynamic_in_restrictions" and select("#",...) == 2 and
       type(value) == "table" and not next(value) and not getmetatable(value) and
       type(sobj.id) == "number" then q = {obj=sobj} end
    local t = self:get(sobj,ql_token,q)
    if t == ql_token then return end)lua") &&
        replace("function net_base:get()", "function net_base:get(key,q)") &&
        replace("self:_read(t, stpk, uppk)", "if key == ql_token and q and ql_apply(q,self,stpk,uppk) then return ql_token end\n    self:_read(t, stpk, uppk)");
#else
    return replace("function c_net_packet:get(sobj)",std::string(packets)+"function c_net_packet:get(sobj,key,q)") &&
        replace("return this.get(sobj):get()", "return this.get(sobj):get(key,q)") &&
        replace("function c_net_packet:set(t, sobj, noconvert)", "function c_net_packet:set(t, sobj, noconvert,key,q)") &&
        replace("this.get(sobj):set(t)", "this.get(sobj):set(t,key,q)") &&
        replace("local t = self:get(sobj)",R"lua(local q
    local key,value = ...
    if ql_gate() and key == "dynamic_in_restrictions" and select("#",...) == 2 and
       type(value) == "table" and not next(value) and not getmetatable(value) and
       type(sobj.id) == "number" then q = {obj=sobj} end
    local t = self:get(sobj,ql_token,q))lua") &&
        replace("self:set(t,sobj)", "self:set(t,sobj,nil,ql_token,q)") &&
        replace("function net_base:get()", "function net_base:get(key,q)") &&
        replace("self:_read(t, stpk, uppk)", "if key == ql_token and q then ql_capture(q,self,stpk,uppk) end\n    self:_read(t, stpk, uppk)") &&
        replace("function net_base:set(data)", "function net_base:set(data,key,q)\n    if key ~= ql_token then q = nil end") &&
        replace("self.obj:STATE_Read(stpk, self.size)", "ql_check(q,'state',stpk)\n        self.obj:STATE_Read(stpk, self.size)") &&
        replace("self.obj:UPDATE_Read(uppk)", "ql_check(q,'update',uppk)\n        self.obj:UPDATE_Read(uppk)");
#endif
}

struct Input { State vm; const char* name; std::string_view bytes; Metric kind; };
inline thread_local const Input* input;
inline int compile(State vm,const char* data,size_t n,const char* name) {
    const auto* in = input;
    if (in && vm == in->vm && name == in->name && n >= in->bytes.size() &&
        n-in->bytes.size() <= 4096 && !memcmp(data+n-in->bytes.size(),in->bytes.data(),in->bytes.size())) {
        const auto top = api.top(vm);
        try {
            std::string body(in->bytes);
            if (transform(body,in->kind) && api.space(vm,4)) {
                // Only the factory runs here. Namespace setup and the original
                // chunk execute later, on the engine's normal protected call.
                std::string wrapper = "local ql_gate=...; return function(...) ";
                wrapper.append(data,n-in->bytes.size()).append(body).append("\nend");
                if (!api.compile(vm,wrapper.data(),wrapper.size(),name)) {
                    api.closure(vm,in->kind==KeepScript ? keep_gate : gate,0);
                    if (!api.call(vm,1,1,0) && api.type(vm,-1)==6 && api.top(vm)==top+1) {
                        count(in->kind);
                        return 0;
                    }
                }
            }
        } catch (const std::exception&) {}
        api.restore(vm,top);
        count(CompileFailed);
    }
    return api.compile(vm,data,n,name);
}
} // namespace quickload::shadow
