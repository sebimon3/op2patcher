#pragma once

namespace stash {
// Called only on the local actor's Lua thread. Return value data, never a
// binder, object handle, iterator or reference into the storage registry.
inline constexpr char observer[] = R"lua(
local key = ...
local previous, owners, display
-- Inspect only the resolved objects, never the entire displayed stack.
local function deposit_check(obj,section,cat,plan)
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
            if not exo then return "Cannot verify suit" end
            if exo:is_charged()~=false then
                if not exo.get_charge_info then return "Charged suit cannot be inspected" end
                local c=exo:get_charge_info()
                assert(c.charge>=0 and c.charge<=1)
                plan("Discharge",c.section,9,math.floor(math.round(c.charge,2)*100+.5),c.charge)
            end
        end
    elseif section:find("player") then
        local flash=player_ogg.work_flash_return()
        if flash~=-1 then
            if not player_ogg.s_stop or not player_ogg.ring_set or not player_ogg.work_flash_set then
                return "Music player in use"
            end
            assert(type(flash)=="number")
            plan("Stop",nil,nil,nil,flash)
        end
    elseif section:find("portable_charger") then
        local state=obj:binded_object().binderDataTable
        if next(state.than) or next(state.what) then return "Empty the charger first" end
    elseif section:find("arc_art_box_") then
        for _,value in pairs(obj:binded_object().binderDataTable) do
            if type(value)~="table" or not value.section then return "Cannot verify container contents" end
            plan("Empty",value.section,7,100)
        end
    end
end
local function transfer(command, actor, bags, carried, info)
    local approved=command:match("\nconfirm\n(.*)$")
    if approved then command=command:sub(1,#command-#approved-8) end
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
    local effects,extras={},{}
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
                    local action,cell,charge
                    local function plan(kind,extra,group,cond,state)
                        assert(#effects<512)
                        if extra then
                            assert(#extra<=128 and extra:match("^[%w_.%-]+$") and system_ini():section_exist(extra))
                            assert(not info[extra] or info[extra].cat==group)
                            local key=id..":"..extra..":"..cond
                            local out=extras[key]
                            if not out then
                                local existing=bag.storage_data[group]
                                if not index(helper,existing,extra,cond) then
                                    sizes[id]=(sizes[id] or size(helper,bag.storage_data))+#extra+12
                                end
                                out={bag=bag,cat=group,section=extra,condition=cond,count=0}
                                extras[key]=out
                            end
                            assert(out.cat==group)
                            out.count=out.count+1
                        end
                        action=kind
                        cell,charge=extra,state
                        effects[#effects+1]=table.concat({kind,item.id,section,id,extra or "-",cond or 0,
                            string.format("%.17g",state or 0)}," ")
                    end
                    local ok,reason=pcall(deposit_check,item.object,section,cat,plan)
                    if not ok then return "no:Cannot verify item state: use the rucksack directly" end
                    if reason then return "no:"..reason end
                    reserved[item.id]=true
                    if sizes[id] and sizes[id]>6000 then return "no:Rucksack full" end
                    schedule({id=item.id,target=target,n=item.count,section=section,action=action,
                        object=item.object,cell=cell,charge=charge})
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
    table.sort(effects)
    local token=table.concat(effects,"\n")
    if approved and (token=="" or token~=approved) then return "no:Item state changed. Try again." end
    if not approved and token~="" then return "ask:"..token end
    -- Prepare generated records before emptying an object. Do not mix an
    -- extraction with a withdrawal of the same record in one operation.
    for _,out in pairs(extras) do
        local rows=out.bag.storage_data[out.cat] or {}
        local k=index(helper,rows,out.section,out.condition)
        if k then
            if reserved[rows[k]] then return "no:Separate the special transfer from restocking" end
            out.existing=rows[k]
        else
            local staged={}
            out.key=insert(helper,staged,out.section,out.cat,out.condition,nil,out.count)
            out.new=assert(staged[out.key])
            assert(not rows[out.key] and out.new.params.count==out.count)
        end
    end
    local function apply()
        -- All capacity and confirmation checks above precede these stock calls.
        local stopped=false
        for _,t in ipairs(tasks) do
            if t.action=="Discharge" then
                local c=t.object:get_exo_outfit():discharge()
                assert(c.section==t.cell and c.charge==t.charge)
            elseif t.action=="Empty" then
                t.object:binded_object().binderDataTable={}
            elseif t.action=="Stop" and not stopped then
                player_ogg.ring_set(false)
                player_ogg.s_stop()
                player_ogg.work_flash_set(-1)
                assert(player_ogg.work_flash_return()==-1)
                stopped=true
            end
        end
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
        for _,out in pairs(extras) do
            local root=out.bag.storage_data
            root[out.cat]=root[out.cat] or {}
            local rows=root[out.cat]
            local row=out.existing or rows[index(helper,rows,out.section,out.condition)]
            if row then row.params.count=row.params.count+out.count
            else
                assert(not rows[out.key])
                rows[out.key]=out.new
            end
        end
    end
    give_info("biznes_remove_special_item")
    local ok=pcall(apply)
    disable_info("biznes_remove_special_item")
    return ok and "ok" or "error"
end
local immuneFields={"burn","shock","strike","wound","radiation","telepatic","chemical_burn","explosion","fire_wound"}
local function vector(t)
    local v={}
    for k,n in pairs(t) do
        assert(type(k)=="number" and k%1==0 and k>=0 and k<=10 and math.abs(n)<=100)
    end
    for i=0,10 do v[i+1]=math.floor((t[i] or 0)*1000000+.5) end
    return table.concat(v," ")
end
local function absorption(ini,sec)
    if not ini:line_exist(sec,"hit_absorbation_sect") then return end
    local group=ini:r_string(sec,"hit_absorbation_sect")
    if not ini:section_exist(group) then return end
    local values={}
    for i,field in ipairs(immuneFields) do
        local name=field.."_immunity"
        if not ini:line_exist(group,name) then return end
        values[i-1]=1-ini:r_float(group,name)
    end
    return vector(values)
end
-- Same actor-relative units as the stock artifact informer. Keep inventory
-- irradiation separate from the equipped radiation recovery rate.
local function catalog(ini,eligible)
    local condition=ini:r_string("actor","condition_sect")
    local function base(field)
        assert(ini:line_exist(condition,field))
        local n=ini:r_float(condition,field)
        assert(n>0)
        return n
    end
    local fields={"health_restore_speed","psy_health_restore_speed","power_restore_speed",
        "bleeding_restore_speed","satiety_restore_speed","additional_weight","jump_speed_delta",
        "inventory_radiation","radiation_restore_speed"}
    local scale={100/base("satiety_health_v"),100/base("psy_health_v"),1/base("satiety_power_v"),
        100/base("wound_incarnation_v"),100/base("satiety_v"),1,1,1/base("radiation_v"),-1/base("radiation_v")}
    local sections,records={},{}
    ini:iterate_sections(function(_,sec)
        if ini:line_exist(sec,"class") and ini:r_string(sec,"class")=="ARTEFACT" and
           ini:line_exist(sec,"inv_name") and sec:match("^[%w_%.%-]+$") and #sec<=128 then
            sections[#sections+1]=sec
        end
    end)
    table.sort(sections)
    for _,sec in ipairs(sections) do
        if eligible(sec) then
            local values=absorption(ini,sec)
            if values then
                local mods={}
                for i,key in ipairs(fields) do
                    local n=ini:line_exist(sec,key) and ini:r_float(sec,key) or 0
                    local v=math.floor(n*scale[i]*100+.5)
                    assert(math.abs(v)<=10000000000)
                    mods[i]=string.format("%.0f",v)
                end
                records[#records+1]={sec,values,table.concat(mods," ")}
            end
        end
    end
    assert(#records<=1024)
    return records
end
local function recipes(ini,known)
    local mod=assert(rawget(_G,"amk_mod"))
    local rows={}
    for _,zone in ipairs({"_zharka","_galant","_buzz","_fountain","_mincer","_mosquito_bald",
        "_gravi_zone","_ice","_sphere","_zavesa","_smallrain","_sakbuzz_average"}) do
        -- This is the transmutator's read-only, info-portion-filtered list.
        local list,name=mod.fill_recepti_est(zone)
        for _,r in pairs(list) do
            for output in pairs(r.cel or {}) do
                if not known then
                    local ids={}
                    for input in pairs(r.komp) do ids[#ids+1]=input end
                    table.sort(ids)
                    local route=output.."|"..table.concat(ids,",").."|"..name
                    assert(#route<1000 and not route:find("%c"))
                    rows[#rows+1]=route
                elseif known[output] then
                    local parts={}
                    for input in pairs(r.komp) do
                        local label=ini:line_exist(input,"inv_name") and
                            game.translate_string(ini:r_string(input,"inv_name")) or input
                        parts[#parts+1]=label
                    end
                    table.sort(parts)
                    local t=mod.get_af_transform_param("vremya",r,list)
                    local chance=mod.get_af_transform_param("v_udachi",r,list)
                    local tip=string.format("%s  /  %dd %dh %dm  /  %d%% nominal: %s",name,
                        t[1],t[2],t[3],chance,table.concat(parts," + "))
                    rows[#rows+1]=output.."\t"..tip:gsub("%c"," "):sub(1,800)
                end
            end
        end
    end
    table.sort(rows)
    return rows
end
local records
local function snapshot(binder,command,artifacts,planner)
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
    if not prior then records=nil end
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
        if id>=0 then add("I",id,section,cat,condition,count) end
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
    local exclude,packArts = {},{}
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
        if artifacts and cat==7 then packArts[#packArts+1]=obj end
        if command then
            carried[#carried+1]={id=obj:id(),section=obj:section(),condition=condition,count=count,object=obj}
        end
    end,actor)
    local onBelt={}
    if actor.iterate_belt then
        actor:iterate_belt(function(obj)
            if obj:is_artefact() then
                add("T",obj:id(),obj:section(),(condition_of(obj,7)))
            end
            if artifacts then onBelt[#onBelt+1]=obj end
        end)
    end
    if artifacts then
        local first=#lines
        local ok=pcall(function()
            local inv=assert(rawget(_G,"Inventory"))
            local function width(sec)
                return ini:line_exist(sec,"inv_grid_width") and ini:r_u32(sec,"inv_grid_width") or 1
            end
            local occupied=0
            for _,obj in ipairs(onBelt) do occupied=occupied+width(obj:section()) end
            add("B",ini:r_u32("inventory","max_belt"),occupied,inv:get_imm_limit(),
                actor:object("af_invul") and 1 or 0,vector(actor:get_immunities_from_belt()))
            local function eligible(sec)
                return ini:line_exist(sec,"belt") and ini:r_bool(sec,"belt") and
                    ini:line_exist(sec,"inv_grid_width") and
                    (width(sec)==1 or (width(sec)==2 and
                        (sec:match("^kolba_") or sec=="osnova_fotik" or sec=="linza_fotik"))) and
                    ini:line_exist(sec,"inv_grid_height") and ini:r_u32(sec,"inv_grid_height")==1
            end
            if not records and ini:line_exist("actor","condition_sect") then
                local valid,result=pcall(catalog,ini,eligible)
                if valid then records=result end
            end
            local known={}
            if records then
                for _,entry in ipairs(records) do
                    local sec=entry[1]
                    if not info[sec] or info[sec].cat==7 then
                        item(-1,sec,7,0,0)
                        add("C",sec,entry[2],entry[3],width(sec))
                        known[sec]=true
                    end
                end
                local valid,rows=pcall(recipes,ini,known)
                if valid then
                    add("K")
                    for _,row in ipairs(rows) do add("R",row) end
                end
            end
            local function live(obj,where)
                if not obj:is_artefact() then return end
                local sec=obj:section()
                item(-1,sec,7,0,0)
                local usable=eligible(sec) and (width(sec)==1 or known[sec]) and not elector:is_quest_item(obj)
                add("A",where,sec,condition_of(obj,7),1,(usable and "1 " or "0 ")..vector(obj:get_immunities()))
            end
            for _,obj in ipairs(onBelt) do live(obj,-1) end
            for _,obj in ipairs(packArts) do live(obj,0) end
            local cache={}
            for id,bag in pairs(bags) do
                for _,row in pairs(bag.storage_data[7] or {}) do
                    local sec=row.section
                    if not cache[sec] then
                        local valid,values=pcall(function()
                            return eligible(sec) and (width(sec)==1 or known[sec]) and absorption(ini,sec) or ""
                        end)
                        cache[sec]=valid and values or ""
                    end
                    local usable=cache[sec]~="" and bag.storage_config.ui_tool=="string_ui"
                    add("A",id,sec,row.params.condition,row.params.count,(usable and "1 " or "0 ")..
                        (cache[sec]~="" and cache[sec] or vector({})))
                end
            end
        end)
        if not ok then for i=#lines,first+1,-1 do lines[i]=nil end end
    end
    if planner and not command then
        local valid,rows=pcall(recipes,ini,nil)
        if valid then
            add("U")
            for _,route in ipairs(rows) do add("U",route) end
        end
    end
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
