#pragma once

#include "stash.h"

namespace stash::index {
// Read-only by construction: no locations from this view are part of a
// transferable Snapshot. Scans are scoped to one open popup.
struct Bag {
    std::string level, caption, identity;
    Point position{};
};
struct Stock {
    std::string section, name;
    int bag, count;
};
struct Index {
    std::map<std::string,int> carried;
    std::string here;
    Point actor{};
    std::map<int,Bag> bags;
    std::vector<Stock> rows;
    int skipped=0;
};
struct State {
    uint64_t ticket=0, finished=0;
    int percent=0;
    std::shared_ptr<const Index> result;
};
void start();
void cancel();
State read();
uint64_t pending();
void accept(uint64_t ticket,const char* bytes,size_t length,uint64_t now);

// Separate from the interactive index: a goal scan cannot replace the
// player's open results or submit a transfer. Local and global samples each
// include carried items from the very same actor update as storage.
enum class Scan { Popup, Local, Global };
void watch(uint64_t now,bool local,bool global,bool includeNearby,
           const std::string& localIds={},const std::string& globalIds={},bool interactive=false);
std::string filter(Scan scan,uint64_t ticket);
bool include_nearby(uint64_t ticket);
uint64_t due(Scan scan,uint64_t now);
void observe(Scan scan,uint64_t ticket,const char* bytes,size_t length,uint64_t now);
State sample(Scan scan,uint64_t now);

// Use the game's server-object traversal in slices. Only numeric candidate
// IDs survive a slice. Re-resolve every object, location and storage record
// together on the final actor update, without creating any default entries.
inline constexpr char script[]=R"lua(
local key=...
local token,ids,first,where,owner
local function scan(binder,request,goals,nearby,inventoryOnly,filter)
    local actor=db.actor
    if not actor or not binder.object or actor:id()~=binder.object:id() or
       not actor:alive() or not level.present() then return end
    local here=level.name()
    if token~=request or where~=here or not owner or owner[1]~=binder then
        token,ids,first,where=request,{},1,here
        owner=setmetatable({binder},{__mode="v"})
    end
    local last=nearby and 65534 or math.min(first+1023,65534)
    if nearby and not inventoryOnly then
        local origin=actor:position()
        for id in pairs(db.storage) do
            if type(id)=="number" and id>0 and id<65535 then
                local obj=level.object_by_id(id)
                if obj and obj:section()=="m_inventory_box" and not obj:parent() and
                   obj:position():distance_to(origin)<=150 then
                    assert(#ids<1024)
                    ids[#ids+1]=id
                end
            end
        end
    elseif not nearby then
        for id=first,last do
            local obj=ai:object(id)
            if obj and obj:section_name()=="m_inventory_box" then
                assert(#ids<1024)
                ids[#ids+1]=id
            end
        end
    end
    first=last+1
    if last<65534 then return tostring(math.floor(last*100/65534)) end
    local list=ids
    token,ids,owner=nil,nil,nil
    local lines,names={},{}
    local function add(...)
        assert(#lines<33000)
        lines[#lines+1]=table.concat({...},"\t")
    end
    local function xyz(p)
        return math.floor(p.x*100+.5),math.floor(p.y*100+.5),math.floor(p.z*100+.5)
    end
    local function label(k)
        local v=game.translate_string(k)
        return ((v and v~="" and v or k):gsub("%c"," "))
    end
    add("L",here,xyz(actor:position()))
    local wanted
    if goals and filter and filter~="" then
        wanted={}
        for id in filter:gmatch("[^\n]+") do wanted[id]=true end
    end
    if goals then
        local elector=safe_ItemElector.GetItemElectorClass()
        local seen,counts={},{}
        local function collect(obj)
            if not obj then return end
            local id=obj:id()
            if seen[id] then return end
            seen[id]=true
            local sec,n=obj:section(),1
            if wanted and not wanted[sec] then return end
            if elector:is_ammo(obj) or elector:is_grenade(obj) then
                n=math.max(1,safe_utils.GetAmmoSizeByObj(obj))
            end
            counts[sec]=(counts[sec] or 0)+n
        end
        for slot=0,actor.slots-1 do collect(actor:item_in_slot(slot)) end
        actor:iterate_inventory(function(_,obj) collect(obj) end,actor)
        if actor.iterate_belt then actor:iterate_belt(collect) end
        for sec,n in pairs(counts) do add("C",sec,n) end
        if #list==0 then
            add("Z",0,0)
            return table.concat(lines,"\n").."\n"
        end
    end
    local manager=rawget(_G,"safe_StealManager").GetStealManagerClass()
    local ini=system_ini()
    local skipped=0
    for _,id in ipairs(list) do
        local obj=ai:object(id)
        local k="storage_"..id
        if obj and obj.id==id and obj:section_name()=="m_inventory_box" and
           obj.parent_id==65535 and graph:valid_vertex_id(obj.m_game_vertex_id) and
           not manager:IsStolen(id) then
            local map=object_level_name(obj)
            local cfg=keyvals("storages_config"):get(k)
            local root=keyvals("storages"):get(k)
            if map and (not nearby or map==here) and type(root)=="table" and cfg and
               (cfg.ui_tool=="string_ui" or cfg.ui_tool=="icon_ui") then
                local live=map==here and level.object_by_id(id)
                local p=obj.position
                if live then
                    local b=live:binded_object()
                    assert(live:section()=="m_inventory_box" and not live:parent() and
                           b and b.classname=="SafeBinder" and b.storageID==k and b.storage_data==root)
                    p=live:position()
                end
                add("B",id,map,label(map),xyz(p))
                local totals={}
                for cat,rows in pairs(root) do
                    for _,r in pairs(rows) do
                        local sec,n=r.section,r.params.count
                        assert(r.params.itype==cat and type(sec)=="string" and
                               type(n)=="number" and n>=1 and n<=1000000 and math.floor(n)==n)
                        if not wanted or wanted[sec] then totals[sec]=(totals[sec] or 0)+n end
                    end
                end
                for sec,n in pairs(totals) do
                    if goals then names[sec]=sec end
                    if not names[sec] then
                        names[sec]=ini:section_exist(sec) and ini:line_exist(sec,"inv_name") and
                            label(ini:r_string(sec,"inv_name")) or sec
                    end
                    add("I",sec,names[sec],n)
                end
            else skipped=skipped+1 end
        else skipped=skipped+1 end
    end
    add("Z",#list,skipped)
    return table.concat(lines,"\n").."\n"
end
debug.getregistry()[key]=scan
return scan
)lua";
} // namespace stash::index
