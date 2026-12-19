#pragma once

#include <iterator>

namespace saves {
inline const char* level(unsigned graph) {
    // Stock OP-2.2 graph ranges, not inferred from the save filename.
    static constexpr struct { unsigned first; const char* name; } levels[]={
        {0,"Cordon"},{252,"Garbage"},{416,"Agroprom"},{703,"Agroprom Underground"},
        {811,"Dark Valley"},{1109,"Lab X18"},{1168,"Bar"},{1308,"Wild Territory"},
        {1438,"Yantar"},{1529,"Lab X16"},{1545,"Army Warehouses"},{1862,"Radar"},
        {2117,"Pripyat"},{2273,"CNPP"},{2402,"Sarcophagus"},{2467,"Monolith Control"},
        {2517,"CNPP 2"},{2661,"Lab X10"},{2792,"ATP"},{2862,"Cave"},{2881,"Bubble"},
        {2886,"Aver"},{2909,"Aver Cave"},{2988,"Limansk"},{3028,"Hospital"},
        {3076,"Generators"},{3153,"War Lab"},{3224,"Red Forest"},{3324,"Lost Village"},
        {3337,"Swamps"},{3582,"Dead City"},{3660,"Zaton"},{3700,"Jupiter"},
        {3748,"Eastern Pripyat"},{3771,"Jupiter Underground"},{3830,"Lab X8"},
        {3851,"DShor"},{4203,"Lab X5"},{4247,"Kurchatov"},{4295,"Lab X14"},
        {4379,"Darkscape"},{4702,"Predbannik"},{4887,"Perimeter"},{5015,"Forest"},
        {5408,"Science Station"},{5668,"Lab X17"},{5751,"Damned"},{5983,"Industrial Zone"},
        {6465,"Catacombs"},{6638,"Lost Valley"},{7385,"Swamp"},{7751,"Anomaly Fields"},
        {8051,"Lab X9"},{8118,"Basement"},{8166,"Rostok Factory"},{8397,"Outskirts"},
        {9060,"Forgotten"},{9352,"East Cordon"},{9955,"Utilities"},{10309,"D6"},
        {10501,"Collector"},{10550,"Massive"},{10795,"Rail Station"},{11275,"Polesie"},
        {11713,"Lab X19"},{11868,"Unknown"}
    };
    for (auto i=std::rbegin(levels);i!=std::rend(levels);++i)
        if (graph>=i->first) return i->name;
    return "Unknown";
}
}
