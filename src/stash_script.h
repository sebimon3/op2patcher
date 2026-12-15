#pragma once

namespace stash {
// Called only on the local actor's Lua thread. Return value data, never a
// binder, object handle, iterator or reference into the storage registry.
inline constexpr char observer[] = R"lua(
local key = ...
local previous, owners, display
-- The list UI can split an object into several records or change global
-- playback state. Only accept deposits that have a one-record representation.
local function deposit_check(obj,section,cat)
    if cat==1 then
        if section=="wpn_shmel" or obj:has_silencer()~=false or obj:has_scope()~=false or
           obj:has_grenadelauncher()~=false or obj:get_ammo_in_magazine()~=0 then
            return "Loaded or modified item: use the rucksack directly"
        end
    elseif cat==4 then
        local class=obj:clsid()
        assert(class and clsid.equ_exo)
        if class==clsid.equ_exo then
            local exo=obj:get_exo_outfit()
            if not exo or exo:is_charged()~=false then return "Charged suit: use the rucksack directly" end
        end
    elseif section:find("player") then
        if player_ogg.work_flash_return()~=-1 then return "Music player in use" end
    elseif section:find("portable_charger") then
        local state=obj:binded_object().binderDataTable
        if next(state.than) or next(state.what) then return "Empty the charger first" end
    elseif section:find("arc_art_box_") then
        if next(obj:binded_object().binderDataTable) then return "Empty the artifact container first" end
    end
end
local function transfer(command, actor, bags, carried, info)
    local radius = tonumber(command:match("^(%d+)\n"))
    local viewer = safe_StorageViewer.StorageViewer
    local size, index, insert = viewer.GetDataSize, viewer.GetItemIndex, viewer.InsertToTableGrouped
    local ordinary, ammo = viewer.SpawnOrdinaryItem, viewer.SpawnAmmoItem
    if not size or not index or not insert or not ordinary or not ammo or
       safe_StorageViewer.MAXCAPACITY ~= 6000 then return "no:Unsupported storage version" end
    if has_info("biznes_remove_special_item") or has_info("save_prohibited") then
        return "no:Storage busy or saving restricted"
    end
    local helper = {GetItemIndex=index}
    local back=tonumber(command:match("^%d+\nback (%d+)\n"))
    local destination=back or tonumber(command:match("^%d+\nto (%d+)\n"))
    if destination then
        -- Stage touched categories privately; retain the registered storage roots.
        local staged, seen = {}, {}
        local function category(id,cat)
            local bag=bags[id]
            if not bag or owners[id]~=bag or bag.object:position():distance_to(actor:position())>radius or
               keyvals("storages"):get(bag.storageID)~=bag.storage_data then return nil,"Rucksack changed" end
            if bag.storage_config.ui_tool~="string_ui" then return nil,"Use the icon-mode rucksack directly" end
            local root=bag.storage_data
            if not staged[root] then staged[root]={} end
            if not staged[root][cat] then
                local copy={}
                for k,row in pairs(root[cat] or {}) do
                    local p=row.params
                    if seen[row] or seen[p] or p.itype~=cat then return nil,"Invalid stored record" end
                    seen[row],seen[p]=true,true
                    local r,q={},{}
                    for field,value in pairs(row) do r[field]=value end
                    for field,value in pairs(p) do q[field]=value end
                    r.params=q
                    copy[k]=r
                end
                staged[root][cat]=copy
            end
            return staged[root][cat]
        end
        local used, lots = {},0
        for id,section,condition,n in command:gmatch("(%d+) ([%w_.%-]+) (%d+) (%-?%d+)\n") do
            id,condition,n=tonumber(id),tonumber(condition),tonumber(n)
            lots=lots+1
            if id==destination or n<=0 or lots>256 then return "no:Invalid storage move" end
            local cat=info[section].cat
            local to=back and id or destination
            local src,reason=category(back or id,cat)
            if not src then return "no:"..reason end
            local dst,why=category(to,cat)
            if not dst then return "no:"..why end
            if src==dst then return "no:Same storage" end
            local left=n
            for k,row in pairs(src) do
                local p=row.params
                if row.section==section and p.condition==condition then
                    local amount=math.min(left,p.count)
                    left,p.count=left-amount,p.count-amount
                    if p.count==0 then src[k]=nil end
                    if left==0 then break end
                end
            end
            if left~=0 then return "no:Quantity changed" end
            local k=index(helper,dst,section,condition)
            if k then
                local p=dst[k].params
                p.count=p.count+n
            else
                used[to]=(used[to] or size(helper,bags[to].storage_data))+#section+12
                if used[to]>6000 then return "no:Rucksack full" end
                local tmp={}
                k=insert(helper,tmp,section,cat,condition,nil,n)
                if not tmp[k] or dst[k] then return "no:Storage key conflict" end
                dst[k]=tmp[k]
            end
        end
        if lots==0 then return "no:Empty selection" end
        for root,changes in pairs(staged) do
            for cat,rows in pairs(changes) do rawset(root,cat,rows) end
        end
        return "ok"
    end
    local tasks, sizes, reserved = {}, {}, {}
    local boxes=command:match("\nboxes ([%d,]+)\n")
    local nextBox=boxes and boxes:gmatch("(%d+),")
    local function schedule(task)
        tasks[#tasks+1]=task
    end
    -- Resolve every source, capacity and whole object before touching either side.
    for id,section,condition,delta in command:gmatch("(%d+) ([%w_.%-]+) (%d+) (%-?%d+)\n") do
        id,condition,delta = tonumber(id),tonumber(condition),tonumber(delta)
        local bag, meta = bags[id], info[section]
        if not bag or owners[id]~=bag or bag.object:position():distance_to(actor:position())>radius or
           keyvals("storages"):get(bag.storageID)~=bag.storage_data then return "no:Rucksack changed" end
        if bag.storage_config.ui_tool~="string_ui" then return "no:Use the icon-mode rucksack directly" end
        local cat,unit = meta.cat,meta.unit
        if section=="detonator" and unit~=1 then return "no:Unsupported item size" end
        local rows = bag.storage_data[cat]
        local left = math.abs(delta)
        if delta>0 then
            for k,row in pairs(rows or {}) do
                if row.section==section and row.params.condition==condition and not reserved[row] then
                    reserved[row]=true
                    local available=row.params.count
                    while left>0 and available>0 do
                        local n = math.min(left,unit,available)
                        if nextBox and unit>1 then
                            local count=tonumber(nextBox())
                            if not count or count<1 or count>n then return "no:Box sizes changed" end
                            n=count
                        end
                        schedule({rows=rows,k=k,row=row,n=n,cat=cat,unit=unit})
                        available=available-n
                        left=left-n
                        if #tasks>256 then return "no:Move at most 256 objects at once" end
                    end
                end
                if left==0 then break end
            end
        else
            local dest = rows and index(helper,rows,section,condition)
            if not dest then
                sizes[id]=(sizes[id] or size(helper,bag.storage_data))+#section+12
                if sizes[id]>6000 then return "no:Rucksack full" end
            end
            local target = {bag=bag,cat=cat,rows=rows,k=dest}
            if not dest then
                local staged={}
                target.k=insert(helper,staged,section,cat,condition,nil,1)
                target.new=staged[target.k]
                target.new.params.count=0
                if rows and rows[target.k] then return "no:Storage key conflict" end
            end
            local exact=nextBox and unit>1
            local wanted=exact and tonumber(nextBox())
            for _,item in ipairs(carried) do
                if item.section==section and item.condition==condition and not reserved[item.id] and
                   (not exact or item.count==wanted) then
                    if item.count>left then return "no:Choose whole boxes, largest first" end
                    local obj=server_object(item.id)
                    if not obj or obj.parent_id~=actor:id() or obj:section_name()~=section then
                        return "no:Item ownership changed"
                    end
                    local ok,reason=pcall(deposit_check,item.object,section,cat)
                    if not ok then return "no:Cannot verify item state: use the rucksack directly" end
                    if reason then return "no:"..reason end
                    reserved[item.id]=true
                    schedule({id=item.id,target=target,n=item.count,section=section})
                    left=left-item.count
                    if left==0 then break end
                    if exact then wanted=tonumber(nextBox()) end
                end
            end
        end
        if left~=0 then return "no:Quantity changed" end
    end
    if nextBox and nextBox() then return "no:Box sizes changed" end
    if #tasks<1 or #tasks>256 then return "no:Move 1 to 256 objects at once" end
    local function apply()
        for _,t in ipairs(tasks) do
            if t.target then
                local obj=assert(server_object(t.id))
                assert(obj.parent_id==actor:id() and obj:section_name()==t.section)
                local dest=t.target
                local rows=dest.bag.storage_data[dest.cat] or {}
                local row=rows[dest.k] or dest.new
                assert(row and row.section==t.section)
                ai:set_switch_online(t.id,false)
                ai:set_switch_offline(t.id,true)
                release(obj,true)
                dest.bag.storage_data[dest.cat]=rows
                rows[dest.k]=row
                row.params.count=row.params.count+t.n
            else
                local row=t.row
                assert(t.rows[t.k]==row and row.params.count>=t.n)
                if (t.cat==2 or t.cat==3) and row.section~="detonator" then
                    assert(next(ammo(helper,row.section,t.n,t.unit)))
                else
                    assert(ordinary(helper,row.section,row.params.condition,t.cat))
                end
                row.params.count=row.params.count-t.n
                if row.params.count==0 then t.rows[t.k]=nil end
            end
        end
    end
    give_info("biznes_remove_special_item")
    local ok=pcall(apply)
    disable_info("biznes_remove_special_item")
    return ok and "ok" or "error"
end
local function snapshot(binder,command)
    local db, level = rawget(_G,"db"), rawget(_G,"level")
    local actor = db and db.actor
    if not actor or not binder.object or actor:id() ~= binder.object:id() or
       not actor:alive() or not level.present() then return end
    local manager = rawget(_G,"safe_StealManager").GetStealManagerClass()
    local elector = rawget(_G,"safe_ItemElector").GetItemElectorClass()
    local ini = system_ini()
    local lines, info = {}, {}
    -- Retain only display strings from the preceding sample of this actor.
    -- Always re-read quantities, categories and box sizes for transfer checks.
    local prior = owners and owners[0] == binder and display
    local current = {}
    local bags, carried = {}, {}
    local function add(...)
        assert(#lines < 33000)
        lines[#lines+1] = table.concat({...},"\t")
    end
    local function point(id, p)
        add("P",id,math.floor(p.x*100+.5),math.floor(p.y*100+.5),math.floor(p.z*100+.5))
    end
    local function item(id, section, cat, condition, count)
        if not info[section] then
            local function grid(field)
                return ini:line_exist(section,field) and ini:r_u32(section,field)
            end
            local box = 1
            if (cat == 2 or cat == 3) and ini:section_exist(section) then
                box = grid("box_size") or 1
            end
            info[section] = {cat=cat,unit=box}
            local cached = prior and prior[section]
            if cached and cached.cat == cat and cached.unit == box then
                current[section] = cached
                for i=1,#cached do
                    assert(#lines < 33000)
                    lines[#lines+1] = cached[i]
                end
            else
                local start = #lines
                local label = section
                local exists = ini:section_exist(section)
                if exists and ini:line_exist(section,"inv_name") then
                    label = game.translate_string(ini:r_string(section,"inv_name")) or section
                end
                if label == "" then label = section end
                add("S",section,cat,box,(label:gsub("%c"," ")))
                local valid = true
                if exists and ini:line_exist(section,"description") then
                    local key=ini:r_string(section,"description")
                    if key and key~="" then
                        local ok,desc=pcall(game.translate_string,key)
                        valid = ok and type(desc)=="string"
                        if ok and type(desc)=="string" and desc~=key and desc~="" then
                            desc=desc:gsub("%%c%[[^%]]*%]",""):gsub("%c"," "):gsub("\\n"," ")
                            desc=desc:gsub(" +"," "):gsub("^ ",""):gsub(" $","")
                            if #desc>480 then desc=desc:sub(1,477).."..." end
                            if #desc>0 then add("D",section,desc) end
                        end
                    end
                end
                if exists and ini:line_exist(section,"inv_weight") then
                    local kg = ini:r_float(section,"inv_weight")
                    if kg and kg >= 0 and kg < 100000 then add("M",section,math.floor(kg*1000+.5)) end
                end
                if exists then
                    local x,y,w,h = grid("inv_grid_x"),grid("inv_grid_y"),grid("inv_grid_width"),grid("inv_grid_height")
                    if x and y and w and h and w > 0 and h > 0 and x+w <= 163 and y+h <= 81 then
                        add("G",section,x,y,w,h)
                    end
                end
                if valid and exists then
                    local entry = {cat=cat,unit=box}
                    for i=start+1,#lines do entry[#entry+1]=lines[i] end
                    current[section] = entry
                end
            end
        end
        add("I",id,section,cat,condition,count)
    end
    add("L",level.name())
    local weight = actor:total_weight()
    if weight >= 0 and weight < 1000000 then add("W",math.floor(weight*10+.5)) end
    local origin = actor:position()
    point(0,origin)
    for id in pairs(db.storage) do
        if type(id) == "number" and id > 0 and id < 65535 then
            local obj = level.object_by_id(id)
            if obj and obj:section() == "m_inventory_box" and not obj:parent() and
               obj:position():distance_to(origin) <= 150 and not manager:IsStolen(id) then
                local bag = obj:binded_object()
                if bag and bag.classname == "SafeBinder" and bag.storageID == "storage_"..id and
                   (bag.storage_config.ui_tool == "string_ui" or bag.storage_config.ui_tool == "icon_ui") then
                    point(id,obj:position())
                    bags[id]=bag
                    for cat, rows in pairs(bag.storage_data) do
                        for _, row in pairs(rows) do
                            local p = row.params
                            assert(p.itype == cat)
                            item(id,row.section,cat,p.condition,p.count)
                        end
                    end
                end
            end
        end
    end
    local function category(obj)
        return elector:is_weapon(obj) and 1 or elector:is_ammo(obj) and 2 or
            elector:is_grenade(obj) and 3 or elector:is_outfit(obj) and 4 or
            elector:is_kit(obj) and 5 or elector:is_medics(obj) and 6 or
            elector:is_artefact(obj) and 7 or elector:is_mpart(obj) and 8 or 9
    end
    local function condition_of(obj,cat)
        if cat == 1 or cat == 4 or cat == 5 or cat == 7 or cat == 9 or obj:section() == "detonator" then
            return math.modf(math.round(obj:condition(),2)*100)
        end
        return 100
    end
    local exclude = {}
    for slot = 0,actor.slots-1 do
        local obj = actor:item_in_slot(slot)
        if obj and not exclude[obj:id()] then
            exclude[obj:id()] = true
            -- A withdrawal can go straight into an empty slot. Record individual
            -- objects separately; never offer them to the transfer routines.
            local cat = category(obj)
            if cat~=2 and cat~=3 and not elector:is_quest_item(obj) then
                local condition = condition_of(obj,cat)
                add("E",obj:id(),obj:section(),condition)
            end
        end
    end
    actor:iterate_inventory(function(_,obj)
        if exclude[obj:id()] or actor:item_in_belt(obj:id()) or elector:is_quest_item(obj) then return end
        local cat = category(obj)
        local count, condition = 1, condition_of(obj,cat)
        if cat == 2 or cat == 3 then
            count = math.max(1,safe_utils.GetAmmoSizeByObj(obj))
        end
        item(0,obj:section(),cat,condition,count)
        if command then
            carried[#carried+1]={id=obj:id(),section=obj:section(),condition=condition,count=count,object=obj}
        end
    end,actor)
    local bytes=table.concat(lines,"\n").."\n"
    if command then
        if bytes~=previous or not owners or owners[0]~=binder then return "no:Inventory changed. Try again." end
        table.sort(carried,function(a,b) return a.count>b.count or (a.count==b.count and a.id<b.id) end)
        local ok,result=pcall(transfer,command,actor,bags,carried,info)
        return ok and result or "error"
    end
    previous=bytes
    display=current
    bags[0]=binder
    owners=setmetatable(bags,{__mode="v"})
    return bytes
end
if debug and debug.getregistry then debug.getregistry()[key] = snapshot end
return snapshot
)lua";
} // namespace stash
