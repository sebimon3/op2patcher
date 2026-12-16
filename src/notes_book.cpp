#include "notes_book.h"
#include "notes_channel.h"
#include "mini_json.h"
#include <windows.h>
#include <algorithm>

namespace notes {
Note* Book::current() {
    for (auto& n : entries) if (n.id == selected) return &n;
    return nullptr;
}

int Book::new_id() const {
    int id = 1;
    while (std::any_of(entries.begin(),entries.end(),[&](const Note& n){ return n.id == id; })) ++id;
    return id;
}

std::string Book::encode() const {
    auto flag = [](bool b) { return b ? "true" : "false"; };
    std::string s = "{\n  \"version\": 1,\n  \"selected\": " + std::to_string(selected) + ",\n  \"notes\": [";
    for (const auto& n : entries) {
        if (&n != entries.data()) s += ',';
        s += "\n    {\"id\": " + std::to_string(n.id) + ", \"title\": " + json_quote(n.title) +
            ", \"body\": " + json_quote(n.body) + ", \"pinned\": " + flag(n.pinned) +
            ", \"archived\": " + flag(n.archived) + ", \"tasks\": [";
        for (const auto& t : n.tasks) {
            if (&t != n.tasks.data()) s += ", ";
            s += "{\"text\": " + json_quote(t.text) + ", \"done\": " + flag(t.done) + "}";
        }
        s += "]}";
    }
    return s + "\n  ]\n}\n";
}

static bool valid_text(const std::string& s, size_t limit, bool multi = false) {
    if (s.size() > limit) return false;
    for (unsigned char c : s) if (c < 32 && !(multi && (c == '\n' || c == '\t'))) return false;
    return s.empty() || MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0)>0;
}

static bool field(const JsonValue& o, const char* key, JsonValue::Type type) {
    const auto* v = o.find(key);
    return v && v->type == type;
}

static bool bounded_json(const std::string& bytes) {
    if (bytes.empty() || bytes.size() > capacity) return false;
    // The parser is recursive. The schema goes no deeper than a task object.
    bool quoted = false, escaped = false;
    int depth = 0;
    for (unsigned char c : bytes) {
        if (quoted && c < 32) return false;
        if (escaped) escaped = false;
        else if (quoted && c == '\\') escaped = true;
        else if (c == '"') quoted = !quoted;
        else if (!quoted && (c == '[' || c == '{') && ++depth > 5) return false;
        else if (!quoted && (c == ']' || c == '}') && --depth < 0) return false;
    }
    return !quoted && !depth;
}

std::string StashNames::encode() const {
    const bool items=skipItemWarning || !favoriteItems.empty();
    std::string s = std::string("{\n  \"version\": ")+(items?"4":excludedArtifacts.empty()?"2":"3")+",\n  \"rucksacks\": {";
    bool first = true;
    for (const auto& [key,label] : labels) {
        if (!first) s += ',';
        first = false;
        s += "\n    " + json_quote(key) + ": " + json_quote(label);
    }
    auto add = [&](const char* name, const auto& values) {
        s += "\n  },\n  " + json_quote(name) + ": {";
        bool comma = false;
        for (auto& [key,value] : values) {
            if (comma) s += ',';
            s += "\n    "+json_quote(key)+": "+std::to_string(value);
            comma = true;
        }
    };
    add("order",order);
    add("tags",tags);
    add("targets",targets);
    if (items || !excludedArtifacts.empty()) {
        s += "\n  },\n  \"excludedArtifacts\": [";
        for (const auto& key : excludedArtifacts) {
            if (s.back()!='[') s += ',';
            s += "\n    "+json_quote(key);
        }
        if (items) {
            s += "\n  ],\n  \"skipItemWarning\": ";
            s += skipItemWarning ? "true" : "false";
            s += ",\n  \"favoriteItems\": [";
            for (const auto& key : favoriteItems) {
                if (s.back()!='[') s += ',';
                s += "\n    "+json_quote(key);
            }
        }
        return s + "\n  ]\n}\n";
    }
    return s + "\n  }\n}\n";
}

bool StashNames::load(const std::string& bytes) {
    JsonValue root;
    std::string error;
    if (!bounded_json(bytes) || !json_parse(bytes,root,error) ||
        !field(root,"version",JsonValue::Number) ||
        !field(root,"rucksacks",JsonValue::Object)) return false;
    StashNames next;
    const auto version = root.find("version")->number;
    if ((version==2 && root.object.size()==5) || (version==3 && root.object.size()==6) ||
        (version==4 && root.object.size()==8)) {
        if (version==4) {
            if (!field(root,"skipItemWarning",JsonValue::Bool) || !field(root,"favoriteItems",JsonValue::Array)) return false;
            next.skipItemWarning=root.boolean_value("skipItemWarning");
            for (const auto& v : root.find("favoriteItems")->array)
                if (v.type!=JsonValue::String || v.text.empty() || !valid_text(v.text,128) ||
                    !next.favoriteItems.insert(v.text).second) return false;
        }
        if (version>=3) {
            if (!field(root,"excludedArtifacts",JsonValue::Array)) return false;
            for (const auto& v : root.find("excludedArtifacts")->array)
                if (v.type!=JsonValue::String || v.text.empty() || !valid_text(v.text,192) ||
                    !next.excludedArtifacts.insert(v.text).second) return false;
        }
        auto parse = [&](const char* name, auto& values, int limit) {
            if (!field(root,name,JsonValue::Object)) return false;
            for (auto& [key,v] : root.find(name)->object)
                if (key.empty() || !valid_text(key,192) || v.type!=JsonValue::Number ||
                    !(v.number>=0 && v.number<=limit) || int(v.number)!=v.number ||
                    !values.emplace(key,int(v.number)).second) return false;
            return true;
        };
        if (!parse("order",next.order,1000000) || !parse("tags",next.tags,511) ||
            !parse("targets",next.targets,1000000)) return false;
    } else if (version!=1 || root.object.size()!=2) return false;
    for (auto& [key,value] : root.find("rucksacks")->object) {
        if (key.empty() || !valid_text(key,192) || value.type!=JsonValue::String ||
            value.text.empty() || !valid_text(value.text,96) ||
            !next.labels.emplace(key,value.text).second) return false;
    }
    *this = std::move(next);
    return true;
}

bool Book::load(const std::string& bytes) {
    if (!bounded_json(bytes)) return false;
    JsonValue root;
    std::string error;
    if (!json_parse(bytes,root,error) || root.object.size()!=3 || !field(root,"version",JsonValue::Number) ||
        root.find("version")->number!=1 || !field(root,"selected",JsonValue::Number) ||
        !field(root,"notes",JsonValue::Array)) return false;
    Book next;
    const auto& list = root.find("notes")->array;
    if (list.size()>maxNotes) return false;
    const auto selectedId = root.find("selected")->number;
    for (const auto& o : list) {
        if (o.object.size()!=6 || !field(o,"id",JsonValue::Number) || !field(o,"title",JsonValue::String) ||
            !field(o,"body",JsonValue::String) || !field(o,"pinned",JsonValue::Bool) ||
            !field(o,"archived",JsonValue::Bool) || !field(o,"tasks",JsonValue::Array)) return false;
        const auto id = o.find("id")->number;
        if (id<1 || id>maxNotes || int(id)!=id) return false;
        next.selected = int(id);
        if (next.current()) return false;
        Note n{int(id),o.str("title"),o.str("body"),o.boolean_value("pinned"),o.boolean_value("archived")};
        // Older notebooks could retain a pin after archiving.
        if (n.archived) n.pinned = false;
        if (!valid_text(n.title,titleBytes) || !valid_text(n.body,bodyBytes,true) ||
            o.find("tasks")->array.size()>maxTasks) return false;
        for (const auto& t : o.find("tasks")->array) {
            if (t.object.size()!=2 || !field(t,"text",JsonValue::String) || !field(t,"done",JsonValue::Bool) ||
                !valid_text(t.str("text"),taskBytes)) return false;
            n.tasks.push_back({t.str("text"),t.boolean_value("done")});
        }
        next.entries.push_back(std::move(n));
    }
    if (selectedId<0 || selectedId>maxNotes || int(selectedId)!=selectedId) return false;
    next.selected = int(selectedId);
    if ((next.selected && !next.current()) || next.encode().size()>capacity) return false;
    *this = std::move(next);
    return true;
}
} // namespace notes
