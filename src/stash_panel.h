#pragma once
#include "stash.h"
#include "item_browser.h"
#include "artifact_search.h"
#include "stash_icons.h"
#include "notes_book.h"
#include "notes_channel.h"
#include "notes_panel.h"
#include <set>

struct ImFont;
namespace notes { class Panel; }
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
    void connect(notes::Panel*, const notes::Status&, notes::Changes&, const notes::Status&, notes::Changes&, bool items);
    void context(const std::string& id,const std::string& name);
    void menu(bool fromNotes=false);
    std::string update_goals(uint64_t now,bool gameplay);
    bool jump_to_items() const { return jump_; }
    void open_item() { jump_=false; inspect_=menuId_; }
private:
    uint64_t checkedAt_=0, localTicket_=0, globalTicket_=0;
    std::map<std::string,notes::Progress> goals_;
    std::set<std::string> confirmClear_;
    notes::Panel* notebook_=nullptr;
    notes::Changes *noteChanges_=nullptr,*settings_=nullptr;
    const notes::Status* noteStatus_=nullptr;
    bool canBrowse_=false,menuPending_=false,jump_=false;
    std::string menuId_,menuName_,inspect_,notice_;
    double noticeUntil_=0;
    void right_click(const std::string&,const std::string&);
    browser::Browser browser_;
    bool openIndex_=false, indexVisible_=false;
    std::string exactItem_, indexLevel_;
    char indexQuery_[160]{};
    int indexTotal_=0, indexBag_=0;
    uint64_t filteredTicket_=0;
    std::vector<int> indexMatches_;
    void show_index(const std::string& section={});
    void draw_index(float s,ImFont*,uint64_t now);
    bool openList_=false, listVisible_=false, outstanding_=false;
    bool openTrackedPlan_=false;
    char listQuery_[128]{};
    void shopping(float s,ImFont*,const notes::Status&,notes::Changes&,uint64_t now,bool inItems);
    void track(const std::map<std::string,int>& goals,notes::Changes&);
    bool items(float w,float h,float s,ImFont* heading,const notes::Status&,notes::Changes&,uint64_t now);
    ArtifactPlan plan_;
    ArtifactSearch search_;
    int quality_ = 1;
    Resistances targets_{};
    Pool pool_ = Pool::Owned;
    Acquisition acquisition_=Acquisition::Standard;
    bool tools_=false;
    int profile_=0;
    std::set<int> locks_;
    std::set<std::string> avoid_;
    void reset_artifacts();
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
