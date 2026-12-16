#pragma once
#include "stash.h"
#include "item_browser.h"
#include "artifact_search.h"
#include "stash_icons.h"
#include "notes_book.h"
#include "notes_channel.h"
#include <set>

struct ImFont;
namespace stash {
class Panel {
public:
    bool observing = false;
    Icons icons;
    bool draw(uint64_t now, ImFont* face, ImFont* heading, const notes::Status&, notes::Changes&, bool artifacts=false, bool items=false);
    void close();
    void cancel_drag() { drag_ = {}; dial_ = {}; reorder_ = 0; }
    void alt(bool down);
    bool wheel(long delta);
private:
    browser::Browser browser_;
    bool items(float w,float h,float s,ImFont* heading,const notes::Status&,notes::Changes&,uint64_t now);
    ArtifactPlan plan_;
    ArtifactSearch search_;
    int quality_ = 1;
    Resistances targets_{};
    Pool pool_ = Pool::Owned;
    std::set<std::string> expandedArtifacts_;
    char artSearch_[96]{};
    bool modifiers_ = false;
    bool combined_ = false;
    bool instant_ = true;
    bool showItem_ = false;
    Modifiers wanted_{};
    std::array<bool,20> touched_{};
    int inspected_ = -1;
    void artifacts(int column, float s, ImFont* heading, uint64_t now, const notes::Status&, notes::Changes&);
    struct Selection {
        std::string section;
        bool take = false;
        int source = -1, condition = -1;
        bool operator==(const Selection& other) const {
            return section==other.section && take==other.take && source==other.source && condition==other.condition;
        }
    } selected_, anchor_, lastClick_;
    struct Dial {
        Selection row;
        int bag = 0, unit = 1, low = 0, high = 0, steps = 0;
        long remainder = 0;
        bool release = false;
        View routes;
    } dial_;
    Selection hovered_;
    bool alt_ = false;
    void finish_dial(uint64_t now);
    int lastClickCount_ = 0;
    std::vector<Selection> marked_;
    bool allMarked_ = false;
    void clear_marks() { marked_.clear(); anchor_ = lastClick_ = {}; allMarked_ = false; cancel_drag(); }
    std::string weight() const;
    void mark(const Selection&, bool range, bool add);
    int resolve_drop() const;
    std::string destination() const;
    static constexpr int automatic = -2;
    struct Gesture {
        int clicks = 0;
        int limit = 0, unit = 1, count = 1, target = -1;
        bool moving = false, twice = false, releasedHere = false;
        bool sameBag = false;
        bool remove = false, single = false;
        long remainder = 0;
        unsigned row = 0;
    } drag_;
    void send(int destination, int quantity);
    void drop_target(int id, float x, float y, float width, float height);
    void finish_drag();
    enum class Column { Item, Condition, Pack, Stash, Bag, Keep };
    struct Pane {
        Filter filter;
        std::set<std::string> expanded;
        Column sort = Column::Item;
        bool reverse = false;
        bool grouped = false;
        bool scrollTop = false;
    } left_, right_;
    void sort_rows(bool stored);
    std::shared_ptr<const Snapshot> data_;
    View view_;
    bool dirty_ = true, loaded_ = false, batch_ = false, target_ = false;
    int radius_ = 75, bag_ = 0, amount_ = 1;
    std::map<std::string,int> keep_;
    notes::StashNames names_;
    int reorder_ = 0;
    bool save_settings(notes::StashNames, notes::Changes&);
    int action_ = 0;
    char quickSearch_[96]{};
    bool extras_ = false, skip_ = false, useTags_ = true;
    bool changesOnly_ = false;
    std::set<std::string> skipped_;
    std::map<std::string,int> overrides_;
    std::shared_ptr<const Snapshot> review_;
    void quick(float, const notes::Status&, notes::Changes&);
    char name_[97]{};
    uint32_t ticket_ = 0;
    bool full_ = false;
    std::string label(int id) const;
    void select_bag(int id);
    void inventory(bool stored, float s, ImFont* heading);
    void center(float s, ImFont* heading, const notes::Status&, notes::Changes&);
    void preview(float s);
    void draw_history(float s, ImFont* heading);
    std::weak_ptr<const Entry> newest_;
};
} // namespace stash
