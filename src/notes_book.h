#pragma once

#include <string>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace notes {
enum class Source { Nearby, Inventory, Global };
struct StashNames {
    std::map<std::string,std::string> labels;
    std::map<std::string,int> order, tags, targets;
    std::set<std::string> excludedArtifacts;
    std::set<std::string> favoriteItems;
    std::map<std::string,int> tracked;
    std::map<std::string,int> sources;
    Source source(const std::string& id) const {
        auto it=sources.find(id);
        if (it!=sources.end()) return Source(it->second);
        return tracked.count(id)?Source::Nearby:Source::Inventory;
    }
    // Missing keys are inactive; an explicit zero is a real target.
    std::array<std::map<int,int64_t>,3> artifactTargets;
    bool skipItemWarning = false;
    std::string encode() const;
    bool load(const std::string& bytes);
};
struct Task {
    std::string text;
    bool done = false;
    std::string section, name;
    int64_t achieved=0;
    int target=0;
};
struct Embed {
    size_t offset = 0; // UTF-8 byte offset into Note::body
    std::string section, name;
};
struct Note {
    int id;
    std::string title, body;
    bool pinned = false, archived = false;
    std::vector<Task> tasks;
    std::vector<Embed> embeds;
};
struct Book {
    static constexpr int maxNotes = 128, maxTasks = 128, maxEmbeds = 128;
    static constexpr int titleBytes = 256, bodyBytes = 32768, taskBytes = 512;
    static constexpr int embedSectionBytes = 512, embedNameBytes = 512;
    int selected = 0;
    std::vector<Note> entries; // most recently edited first
    Note* current();
    int new_id() const;
    bool move_embed(int sourceNote, size_t sourceIndex, int targetNote, size_t targetOffset);
    bool remove_embed(int noteId, size_t embedIndex);
    std::string encode() const;
    bool load(const std::string& bytes);
};
} // namespace notes
