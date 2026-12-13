#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace loading {
enum class Step { Start, Server, Simulator, Save, Variables, Spawns, Objects, Link,
                  Slots, Queues, Register, World, Sync, Warm };
struct Line {
    Step step{};
    char text[128]{};
    unsigned done{}, total{};

    void format(char (&out)[176]) const {
        if (total && done <= total) std::snprintf(out,sizeof(out),"%s   %u / %u",text,done,total);
        else if (done) std::snprintf(out,sizeof(out),"%s   %u",text,done);
        else std::snprintf(out,sizeof(out),"%s",text);
    }
};

struct Activity {
    std::array<Line,12> lines{};
    unsigned size{};
    bool restoring{};
    Line& current() { return lines[size-1]; }
    void begin(Step step, const char* text, unsigned total = 0) {
        if (size == lines.size()) {
            std::move(lines.begin()+1,lines.end(),lines.begin());
            --size;
        }
        auto& row = lines[size++];
        row = {step};
        std::snprintf(row.text,sizeof(row.text),"%s",text);
        row.total = total;
    }
    void title(const char* operation, const char* localized, unsigned stage) {
        if (stage == 1) *this = {};
        if (!operation) operation = "";
        if (!std::strcmp(operation,"Loading savegame...")) {
            restoring = true;
            begin(Step::Save,localized && *localized ? localized : operation);
        } else if (!std::strcmp(operation,"Starting server...")) begin(Step::Server,operation);
        else if (!std::strcmp(operation,"Loading alife simulator...")) begin(Step::Simulator,operation);
        else if (!std::strcmp(operation,"Prefetching objects...")) begin(Step::Start,operation);
        else if (!std::strcmp(operation,"Restart sim...") || !std::strcmp(operation,"Synchronizing..."))
            begin(Step::Sync,operation);
        else {
            // Only display known engine strings from the developer log. Other
            // titles retain the game's localization (and are never formats).
            constexpr const char* world[] = {
                "Connecting...", "Connecting to...", "Loading object space...", "Loading AI objects...",
                "Loading PH world...", "Loading textures...", "Loading shaders (R2)...",
                "Loading geometry (R2)...", "Loading visuals (R2)...", "Loading details (R2)...",
                "Loading sectors (R2)...", "Loading shaders...", "Loading geometry...",
                "Loading visuals...", "Loading details...", "Loading sectors..."
            };
            for (auto s : world) if (!std::strcmp(operation,s)) { begin(Step::World,s); return; }
            if (localized && *localized) begin(size ? current().step : Step::Start,localized);
        }
    }
    void warm(unsigned left, unsigned total) {
        if (!size || !total || left > total) return;
        if (current().step != Step::Warm) begin(Step::Warm,"PreCache frames",total);
        current().done = total-left;
    }
    unsigned segment() const {
        if (!size) return 0;
        switch (lines[size-1].step) {
        case Step::Server: case Step::Spawns: return 1;
        case Step::Simulator: case Step::Objects: return 2;
        case Step::Link: case Step::Slots: case Step::Queues: case Step::Register: return 3;
        case Step::World: return restoring ? 4 : 3;
        case Step::Sync: return 4;
        case Step::Warm: return 5;
        default: return 0;
        }
    }
    const char* label(unsigned i) const {
        constexpr const char* save[] = {"SAVE","SPAWNS","OBJECTS","REGISTER","SYNC","WARM-UP"};
        constexpr const char* full[] = {"START","SERVER","ALIFE","WORLD","SYNC","WARM-UP"};
        return restoring ? save[i] : full[i];
    }
    float fill(unsigned i) const {
        if (i != segment()) return i < segment() ? 1.f : 0.f;
        const auto& row = lines[size-1];
        // Unknown-length work gets an active marker, never a made-up percentage.
        return row.total && row.done <= row.total ? float(row.done)/row.total : 0.f;
    }
};
} // namespace loading
