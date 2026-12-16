#pragma once

#include <string>
#include <map>
#include <set>
#include <vector>

namespace notes {
struct StashNames {
    std::map<std::string,std::string> labels;
    std::map<std::string,int> order, tags, targets;
    std::set<std::string> excludedArtifacts;
    std::set<std::string> favoriteItems;
    bool skipItemWarning = false;
    std::string encode() const;
    bool load(const std::string& bytes);
};
struct Task {
    std::string text;
    bool done = false;
};
struct Note {
    int id;
    std::string title, body;
    bool pinned = false, archived = false;
    std::vector<Task> tasks;
};
struct Book {
    static constexpr int maxNotes = 128, maxTasks = 128;
    static constexpr int titleBytes = 256, bodyBytes = 32768, taskBytes = 512;
    int selected = 0;
    std::vector<Note> entries; // most recently edited first
    Note* current();
    int new_id() const;
    std::string encode() const;
    bool load(const std::string& bytes);
};
} // namespace notes
