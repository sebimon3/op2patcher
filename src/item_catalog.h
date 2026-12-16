#pragma once

namespace items {
// Read resolved config only. Never instantiate an item or run its scripts.
inline constexpr char catalogScript[] = R"lua(
local key=...
local ini=system_ini()
local function clean(s)
    return (tostring(s or ""):gsub("%%c%[[^%]]*%]",""):gsub("\\n"," "):gsub("%c"," "):gsub(" +"," "):gsub("^ ",""):gsub(" $",""))
end
local function field(sec,k)
    if ini:line_exist(sec,k) then return ini:r_string(sec,k) or "" end
    return ""
end
local function num(sec,k)
    if ini:line_exist(sec,k) then
        local n=ini:r_float(sec,k)
        if n and math.abs(n)<1e12 then return n end
    end
    return nil
end
local function translate(v)
    if v=="" then return "" end
    local ok,s=pcall(game.translate_string,v)
    if ok and type(s)=="string" and s~="" and s~=v then return clean(s) end
    return ""
end
local function label(sec,k)
    local v=field(sec,k)
    local text=translate(v)
    if text=="" and k=="inv_name" then return clean(v) end
    return text
end
-- OP-2's descriptors.script maps non-contiguous inventory slots to UI keys.
local slotNames={[1]=translate("ui_slot_0"),[2]=translate("ui_slot_1"),[13]=translate("ui_slot_2")}
-- II_DOC is also used for props. Prefer stable identifiers and resolved
-- model families over translated text. Identical cases can hold money or files.
local information={
    diplomat=true,kuzay_dipl=true,case_freeman=true,military_tablet=true,
    notebook_hermit=true,note_inbottle=true,dictofon_song=true,dictofon_fenrir=true,
    doktor_diktofon=true,reference_book=true,dimak_book=true,publicity_material=true,
    plastinka=true,video_cartridge=true,akill_mono_note=true,hardware=true,
    chemodan_monolita=true,korobka_sigars=true
}
local physical={
    emb_fridge=true,snp_rings=true,spain_krest=true,icona=true,girl_picture=true,
    cit_doctors_key=true,val_key_to_underground=true,
    nano_plata=true,nano_rosin=true,nano_screw=true,sist_hd=true
}
local function documentCategory(sec,c,quest)
    if information[sec] or sec:match("^quest_case_%d+$") or sec:match("^playboy") or
       sec:match("^secret_prikaz%d*$") or sec:match("^tm_docs%d*$") then return "Documents" end
    if sec=="cube_pda" or sec=="set_plumber" then return "Equipment" end
    local other=quest and "Quest items" or "Miscellaneous"
    if physical[sec] or sec:match("^psevdo_nano_") then return other end
    local path=field(sec,"visual"):lower():gsub("\\","/"):gsub("%.ogf$","")
    local folder,model=path:match("([^/]+)/([^/]+)$")
    if folder=="documents" or folder=="pictures" then return "Documents" end
    if folder=="devices" then
        if model:match("^item_flash") or model:match("^flash_") or model=="item_minipda" or
           (model:match("^item_pda") and (sec:find("pda",1,true) or sec:find("zapis",1,true))) then
            return "Documents"
        end
    end
    if c~="II_DOC" then return end
    if sec=="container_morkov" or sec=="container_ris" or sec=="yachik_edy" then return "Food" end
    if folder=="drugs" then return "Medicine" end
    if folder=="devices" or folder=="workshop_room" or folder=="el_tehnika" or
       sec:match("_toolkit$") or sec=="remontnyi_box" or sec=="metall_detector" then return "Equipment" end
    if sec:match("^snp_note") or not folder then return "Documents" end
    return other
end
-- Use the same class/section precedence as Stashes. A false section
-- override is significant; the class alone can describe several groups.
local elector
local module=rawget(_G,"safe_ItemElector")
if module and type(module.GetItemElectorClass)=="function" then
    local ok,e=pcall(module.GetItemElectorClass)
    if ok and e and e.weapons and e.ammos and e.grenades and
       type(e.get_bool_result_from_tables)=="function" then elector=e end
end
local function storageCategory(sec,c)
    local function matches(t)
        return elector:get_bool_result_from_tables(t.classes,t.sections,c:lower(),sec)
    end
    if matches(elector.weapons) then return "Weapons" end
    if matches(elector.ammos) then return "Ammunition" end
    if matches(elector.grenades) then return "Grenades" end
end
-- Raw game balance fields, not the disabled UI's normalized ratings.
local gameStats={
    {"hit_power","Base hit power"},{"hit_impulse","Hit impulse"},
    {"condition_shot_dec","-Condition loss","%",100},
    {"k_hit","Hit power modifier","x"},{"k_impulse","Impulse modifier","x"},
    {"impair","-Wear modifier","x"},{"blast","Blast power"},{"frag_hit","Fragment power"}
}
-- These use consumable classes for the use callback, not their UI category.
local gear={player=true,matras=true,brin_backback=true,treasure_item=true,
    treasure_seif=true,vzn_treasure_item=true,strelok_turret=true}
local medicine={drug_booster=true,suvorotka=true,maz=true,snp_prime_maz=true,
    snp_prime_maz_green=true,lekar_batya_ari=true,lekar_kalmyak=true,
    snotvornoe_tele=true,shaxter_tele=true}
local function category(sec,c)
    if c=="ARTEFACT" then return "Artifacts" end
    if elector then
        local kind=storageCategory(sec,c)
        if kind then return kind end
    end
    if c=="AMMO" or c:match("^A_") then return "Ammunition" end
    if c:match("^G_") then return "Grenades" end
    if c=="II_EXPLO" then return "Miscellaneous" end
    if c:match("^WP_") or c:match("^W_") then
        return ini:line_exist(sec,"slot") and "Weapons" or "Equipment"
    end
    if c=="E_STLK" or c=="EQU_EXO" then return "Outfits" end
    if c=="II_ANTIR" then
        if sec:match("^arhara_obman%d+$") or sec:match("^science_teleport%d*$") or
           sec=="device_teleport" or sec=="starogil_tele" or sec=="arhara_tele" or
           sec=="snp_sarcofag" then return "Teleports" end
        if gear[sec] or sec:match("^wmd_fly_") then return "Equipment" end
        if sec:match("^money_") or sec:match("^sigaret") or sec=="cigara" or
           sec=="plush_cat" then return "Miscellaneous" end
    end
    if c=="II_FOOD" or c=="II_BOTTL" then return medicine[sec] and "Medicine" or "Food" end
    if sec:match("^part_") or sec:match("^mutant_") then return "Mutant parts" end
    local q=field(sec,"quest_item")
    if c=="II_DOC" or c=="II_ATTCH" or c=="II_ANTIR" or c=="II_MEDKI" then
        local kind=documentCategory(sec,c,q=="true" or q=="1" or q=="on")
        if kind then return kind end
    end
    if q=="true" or q=="1" or q=="on" then return "Quest items" end
    if c=="II_ANTIR" or c=="II_MEDKI" or c=="II_BANDG" then return "Medicine" end
    if c=="II_ATTCH" or c:match("^D_") or c=="TORCH_S" then return "Equipment" end
    return "Miscellaneous"
end
local condition=ini:section_exist("actor") and field("actor","condition_sect") or ""
local function relative(k,factor)
    local n=condition~="" and ini:section_exist(condition) and num(condition,k)
    if n and n>0 then return factor/n end
end
local modifiers={
    {"health_restore_speed","Health regen","%",relative("satiety_health_v",100)},
    {"psy_health_restore_speed","Psy regen","%",relative("psy_health_v",100)},
    {"power_restore_speed","Stamina","",relative("satiety_power_v",1)},
    {"bleeding_restore_speed","Bleed recovery","%",relative("wound_incarnation_v",100)},
    {"satiety_restore_speed","Satiety","%",relative("satiety_v",100)},
    {"additional_weight","Carry weight"," kg",1},{"jump_speed_delta","Jump"," m",1},
    {"inventory_radiation","-Exposure"," Ci",relative("radiation_v",1)},
    {"radiation_restore_speed","Rad removal","",relative("radiation_v",-1)}
}
local protection={{"burn","Burn"},{"shock","Electric shock"},{"strike","Impact"},{"wound","Wound"},
    {"radiation","Radiation"},{"telepatic","Telepathy"},{"chemical_burn","Chemical burn"},
    {"explosion","Explosion"},{"fire_wound","Bullet-proof"}}
local food={{"eat_health","Health"},{"eat_power","Power"},{"eat_satiety","Satiety change"},
    {"eat_psy_health","Psy health"},{"eat_radiation","-Radiation change"},
    {"eat_alcohol","-Alcohol"},{"wounds_heal_perc","Wound healing"},{"eat_max_power","Max power"}}

-- Stock zvuki.use_snd, in ms. Min/max Ogg lengths across eligible variants
-- (including both smoking states). No sound creation, RNG or use callbacks.
local useSounds={}
local function sounds(ids,lo,hi)
    for id in ids:gmatch("%S+") do useSounds[id]={lo,hi or lo} end
end
sounds("medkit medkit_army medkit_scientic",2866)
sounds("bandage",2490)
sounds("antirad suvorotka antizombie d_pantenol",2502)
sounds("kolbasa",7724,8948)
sounds("vodka chernobyl_wine beloe_wine",3968,4520)
sounds("energy_drink",3882,4587)
sounds("sguschenka",3647)
sounds("drug_booster",4587)
sounds("conserva mozg bezoar mushroom",7724)
sounds("bread sweetness",8868,8948)
sounds("sandwich",8868)
sounds("flaska",3793,4520)
sounds("beer_a",3793,4587)
sounds("sigaret cigara",700,9280)
sounds("money_loot money_usa money_euro",3000,5000)
local difficulties={}
for i,key in ipairs({"novice","stalker","veteran","master"}) do
    local name=translate("ui_mm_"..key)
    difficulties[i]=name~="" and name or key
end
local function timing(out,sec)
    local sound=useSounds[sec]
    if sound then
        for i,name in ipairs(difficulties) do
            local floorMs=(i-1)*3000
            local lo=math.max(floorMs,sound[1])
            local hi=math.max(floorMs,sound[2])
            local function seconds(ms) return string.format("%.3g",ms/1000) end
            local span=seconds(lo)..(hi>lo and "-"..seconds(hi) or "").." s"
            out[#out+1]="U:"..name.."="..(i==1 and "None" or span)
        end
    end
    -- Timers.start scales with alife.time_factor; booster and Dream use game time.
    if sec=="drug_booster" then
        local t=num(sec,"boost_time")
        if t and t>0 then out[#out+1]="E:Carry boost: "..string.format("%.4g",t/60).." in-game min" end
    elseif sec=="morphin" then
        out[#out+1]="E:Invulnerability: 40 s at normal speed"
    elseif sec=="energy_drink" then
        out[#out+1]="E:Sleep blocked: +60 in-game min per drink (first 3 between sleeps)"
    elseif sec=="vodka" then
        out[#out+1]="E:Sleep aid window: 10 in-game min"
    end
end

-- Only inspect the stock recipe table if exposed on the existing module.
-- Calling the transmutator itself would filter by save or trigger script effects.
local ingredients,products,notes,routes={},{},{},{}
local function add(t,k,v)
    t[k]=t[k] or {}
    t[k][v]=true
end
local function recipes()
    local mod=rawget(_G,"amk_mod")
    if not mod or not debug or not debug.getupvalue then return end
    local fn=rawget(mod,"fill_recepti_est")
    if type(fn)~="function" then return end
    for i=1,16 do
        local name,book=debug.getupvalue(fn,i)
        if not name then return end
        if type(book)=="table" and type(rawget(book,"anomalii"))=="table" then
            for _,zone in pairs(book.anomalii) do
                for _,r in pairs(zone.recepti or {}) do
                    if not r.not_for_mutator and not r.remove_anomaly and r.komp then
                        for output in pairs(r.cel or {}) do
                            local inputs,ids={},{}
                            for input in pairs(r.komp) do
                                ids[#ids+1]=input
                                if ini:section_exist(input) then
                                    add(ingredients,output,input)
                                    add(products,input,output)
                                    local n=label(input,"inv_name")
                                    inputs[#inputs+1]=n~="" and n or input
                                end
                            end
                            table.sort(inputs)
                            local t=r.vremya or (zone.default or {}).vremya or book.default.vremya
                            local chance=r.v_udachi or (zone.default or {}).v_udachi or book.default.v_udachi
                            local info=clean(string.format("%s / %dd %dh %dm / %d%% nominal",
                                zone.name,t[1],t[2],t[3],chance))
                            add(notes,output,info..": "..table.concat(inputs," + "))
                            table.sort(ids)
                            local defaults=zone.default or {}
                            local loss=r.v_virogd or defaults.v_virogd or book.default.v_virogd
                            local failed=r.virogd or defaults.virogd or book.default.virogd
                            -- Only estimate stock outcomes: a success or a single Cobblestone.
                            local known=chance+loss==100 and (loss==0 or
                                (failed and failed.af_buliz and next(failed)=="af_buliz" and not next(failed,"af_buliz")))
                            if #ids>0 then add(routes,output,table.concat(ids,",").."|"..info.."|"..(known and chance or -1)) end
                        end
                    end
                end
            end
            return
        end
    end
end
pcall(recipes)
-- Stock descriptor weapon fields, resolved without instantiating items so the
-- ammunition lists can also be inverted for ammunition details.
local zoom={[100]=1,[93]=1.2,[75]=1.5,[70]=1.6,[65]=1.8,[56]=2,[45]=2.5,
    [37]=3,[32]=3.5,[28]=4,[25]=4.5,[22]=5,[20]=5.5,[18]=6,[16]=7,[14]=8,
    [12]=9,[11]=10,[10]=11,[9]=12,[8]=14,[7]=16,[6]=18,[5]=22}
local swapParams={wpn_ognemet=true,wpn_ognemet_m1=true,wpn_kriss_super_v=true,
    wpn_kriss_m1=true,wpn_sw=true,wpn_hostel=true}
local function trim(s) return (s:gsub("^%s+",""):gsub("%s+$","")) end
local function fakeScope(sec)
    if not ini:line_exist(sec,"grenade_launcher_name") then return false end
    local name=field(sec,"grenade_launcher_name")
    return name~="" and ini:section_exist(name) and
        ini:line_exist(name,"scope_texture") and field(name,"scope_texture")==""
end
local weaponAmmo,ammoUsers={},{}
local function addAmmo(weapon,ammo)
    ammo=trim(ammo)
    if ammo=="" or not ini:section_exist(ammo) then return end
    local list=weaponAmmo[weapon]
    if not list then list={};weaponAmmo[weapon]=list end
    for _,id in ipairs(list) do if id==ammo then return end end
    list[#list+1]=ammo
    local users=ammoUsers[ammo]
    if not users then users={};ammoUsers[ammo]=users end
    users[weapon]=true
end
ini:iterate_sections(function(_,sec)
    if type(sec)~="string" or #sec>128 or not sec:match("^[%w_%.%-\128-\255]+$") or
       not ini:line_exist(sec,"slot") then return end
    local slot=num(sec,"slot")
    if not slot or slot==0 then return end
    for item in (field(sec,"ammo_class")..","):gmatch("([^,]*),") do addAmmo(sec,item) end
    if not fakeScope(sec) and ini:line_exist(sec,"grenade_class") and
       ini:line_exist(sec,"grenade_launcher_status") and
       (num(sec,"grenade_launcher_status") or 0)>0 then
        for item in (field(sec,"grenade_class")..","):gmatch("([^,]*),") do
            addAmmo(sec,item)
        end
    end
end)
local function row(sec)
    local c=field(sec,"class")
    local cat=category(sec,c)
    local name=label(sec,"inv_name")
    local technical=c=="" or c=="O_PHYS_S" or c=="P_DSTRBL" or name=="" or sec:match("^fake_") or sec:match("_base$")
    local function value(k)
        local n=num(sec,k)
        return n and string.format("%.8g",n) or ""
    end
    local out={sec,name,label(sec,"description"),cat,value("inv_grid_x"),value("inv_grid_y"),
        value("inv_grid_width"),value("inv_grid_height"),value("inv_weight"),value("cost"),technical and "1" or "0"}
    local function stat(k,n,unit)
        if n and math.abs(n)>.00001 then
            out[#out+1]="S:"..k.."="..string.format("%.6g",math.floor(n*10000+.5)/10000)..unit
        end
    end
    timing(out,sec)
    if c=="D_SIMDET" then
        stat("Detection radius",num(sec,"radius")," m")
        stat("Buzzer radius",num(sec,"buzzer_radius")," m")
    end
    if cat=="Weapons" or cat=="Ammunition" or cat=="Grenades" or cat=="Equipment" then
        local slot_num=tonumber(field(sec,"slot"))
        if cat~="Equipment" then
            local slot_name=slotNames[slot_num]
            if slot_name and slot_name~="" then out[#out+1]="S:Slot="..slot_name end
            for _,p in ipairs(gameStats) do
                local n=tonumber(field(sec,p[1]))
                if n and math.abs(n)<1e12 then
                    out[#out+1]="S:"..p[2].."="..string.format("%.6g",n*(p[4] or 1))..(p[3] or "")
                end
            end
        end
        if cat=="Weapons" and slot_num and slot_num>0 then
            for _,ammo in ipairs(weaponAmmo[sec] or {}) do
                local name=label(ammo,"inv_name")
                out[#out+1]="S:Ammunition="..(name~="" and name or ammo)
                out[#out+1]="L:Ammunition="..ammo
            end
            local fire=num(sec,"fire_distance")
            local silenced=num(sec,"silencer_fire_distance")
            if silenced then
                local effective,range=silenced,fire
                if swapParams[sec] then effective,range=fire,silenced end
                stat("Effective range",effective," m")
                stat("Shooting range",range or fire," m")
            else
                stat("Shooting range",fire," m")
            end
            stat("Rate of fire",num(sec,"rpm")," rpm")
            stat("Magazine capacity",num(sec,"ammo_mag_size")," rounds")
            for _,addon in ipairs({"scope","silencer","grenade_launcher"}) do
                local status=num(sec,addon.."_status")
                if status==1 then
                    local name=translate("ui_integrated")
                    local kind=translate(addon)
                    name=name.." "..(kind~="" and kind or addon)
                    if addon=="scope" then
                        local z=zoom[num(sec,"scope_zoom_factor")]
                        if z then name=name.." "..z.."x" end
                    end
                    out[#out+1]="S:Attachment="..clean(name)
                elseif status==2 then
                    local addonSec=field(sec,addon.."_name")
                    local name=label(addonSec,"inv_name")
                    if name~="" then
                        out[#out+1]="S:Attachment="..name
                        if addonSec~="" then out[#out+1]="L:Attachment="..addonSec end
                    end
                end
            end
        elseif cat=="Ammunition" or cat=="Grenades" then
            local function changed(k,label,unit)
                local n=num(sec,k)
                if n and math.abs(n-1)>.00001 then stat(label,n,unit) end
            end
            changed("k_dist","Range modifier","x")
            changed("k_disp","Dispersion modifier","x")
            changed("k_pierce","Penetration modifier","x")
            local pellets=num(sec,"buck_shot")
            if pellets and pellets>1.00001 then stat("Pellets",pellets,"") end
            local explosive=field(sec,"explosive")
            if explosive~="" and explosive~="off" and explosive~="false" and explosive~="0" then
                out[#out+1]="S:Explosive=Yes"
            end
            local tracer=field(sec,"tracer")
            if tracer~="" and tracer~="off" and tracer~="false" and tracer~="0" then
                out[#out+1]="S:Tracer=Yes"
            end
            local users={}
            for weapon in pairs(ammoUsers[sec] or {}) do
                local name=label(weapon,"inv_name")
                users[#users+1]={name~="" and name or weapon,weapon}
            end
            table.sort(users,function(a,b) return a[1]<b[1] end)
            if #users>0 then
                local names={}
                for _,user in ipairs(users) do
                    names[#names+1]=user[1]
                    out[#out+1]="L:Used by="..user[2]
                end
                out[#out+1]="S:Used by="..table.concat(names,", ")
            end
        end
        out[#out+1]="G:inventory"
        local w,h=tonumber(out[7]),tonumber(out[8])
        local kg,cost=tonumber(out[9]),tonumber(out[10])
        local function valueStat(label,divisor)
            if cost and cost>=0 and divisor and divisor>0 then
                out[#out+1]="S:Base value / "..label.."="..string.format("%.2f",cost/divisor)
            end
        end
        if w and h and w>0 and h>0 then
            stat("-Inventory cells",w*h,"")
            valueStat("cell",w*h)
        end
        valueStat("kg",kg)
        local count=num(sec,"box_size")
        if count and count>0 then
            stat("Units per box",count,"")
            valueStat("unit",count)
        end
    elseif cat=="Artifacts" or cat=="Outfits" then
        local group=field(sec,"hit_absorbation_sect")
        for _,p in ipairs(protection) do
            if cat=="Outfits" then
                local n=num(sec,p[1].."_protection")
                if n then stat(p[2],100*n,"%") end
            elseif group~="" and ini:section_exist(group) then
                local n=num(group,p[1].."_immunity")
                if n then stat(p[2],100*(1-n),"%") end
            end
        end
        for _,p in ipairs(modifiers) do
            local n=num(sec,p[1])
            if n and p[4] then stat(p[2],math.floor(n*p[4]*100+.5)/100,p[3]) end
        end
        if cat=="Outfits" then
            stat("Carry weight",num(sec,"additional_inventory_weight")," kg")
            stat("Max load bonus",num(sec,"additional_inventory_weight2")," kg")
            stat("-Power loss factor",num(sec,"power_loss"),"")
            local wear=field(sec,"immunities_sect")
            if wear~="" and ini:section_exist(wear) then
                for _,p in ipairs(protection) do
                    stat("-Wear / "..p[2],num(wear,p[1].."_immunity"),"")
                end
            end
        else
            local belt=field(sec,"belt")
            if belt=="true" or belt=="1" or belt=="on" then
                stat("-Belt slots",num(sec,"inv_grid_width"),"")
            end
        end
    elseif cat=="Food" or cat=="Medicine" or c=="II_ANTIR" then
        for _,p in ipairs(food) do
            local n=num(sec,p[1])
            if n then stat(p[2],100*n,"%") end
        end
        stat("Portions",num(sec,"eat_portions_num"),"")
        if sec=="drug_booster" then stat("Carry weight",num(sec,"boost_max_weight")," kg") end
    end
    local q=field(sec,"quest_item")
    if q=="true" or q=="1" or q=="on" then out[#out+1]="T:Quest item" end
    local extra=label(sec,"description_add")
    if extra~="" then out[#out+1]="T:"..extra end
    for text in pairs(notes[sec] or {}) do out[#out+1]="T:"..text end
    if routes[sec] then
        local sorted={}
        for route in pairs(routes[sec]) do sorted[#sorted+1]=route end
        table.sort(sorted)
        for _,route in ipairs(sorted) do out[#out+1]="C:"..route end
    end
    if ingredients[sec] or products[sec] then
        local links={}
        for id in pairs(ingredients[sec] or {}) do links[#links+1]="L:Ingredients="..id end
        for id in pairs(products[sec] or {}) do links[#links+1]="L:Products="..id end
        table.sort(links)
        for _,link in ipairs(links) do out[#out+1]=link end
    end
    return table.concat(out,"\t")
end
local sections,cursor={},1
ini:iterate_sections(function(_,sec)
    if #sec<=128 and sec:match("^[%w_%.%-\128-\255]+$") and
        (ini:line_exist(sec,"inv_name") or ini:line_exist(sec,"inv_grid_x")) then
        sections[#sections+1]=sec
    end
end)
local function step()
    if cursor>#sections then
        if key then debug.getregistry()[key]=nil end
        return ""
    end
    local batch={}
    for i=cursor,math.min(cursor+47,#sections) do batch[#batch+1]=row(sections[i]) end
    cursor=cursor+#batch
    return table.concat(batch,"\n").."\n"
end
if key then debug.getregistry()[key]=step end
return step
)lua";
}
