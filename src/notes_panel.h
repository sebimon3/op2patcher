#pragma once

#include "notes_book.h"
#include "notes_channel.h"
#include "notes_font.h"
#include <functional>
#include <optional>

namespace stash { class Icons; }
struct ImVec2;
namespace notes {
struct NoteTitle {
    int id = 0;
    std::string title;
};
struct EmbedCallbacks {
    std::function<void(const std::string&,const std::string&,ImVec2,float)> icon;
    std::function<void(const std::string&,const std::string&)> rightClick;
};
struct Progress {
    int64_t carried=0, stored=0;
    int goal=1;
    Source source=Source::Inventory;
    bool known=false;
    bool met() const { return known && carried+stored>=goal; }
};
inline constexpr char embedPayloadType[] = "NOTES_ITEM_EMBED";
struct EmbedPayload {
    char section[Book::embedSectionBytes+1]{};
    char name[Book::embedNameBytes+1]{};
    int sourceNote = 0;
    int sourceIndex = -1;
};
class Panel {
public:
    Font font;
    ImFont* face = nullptr;
    ImFont* heading = nullptr;
    void key(unsigned scan, bool down, HKL layout, uint64_t now);
    void reset_keys();
    void prepare(uint64_t now);
    bool ensure_loaded(const Status& status);
    std::pair<bool,bool> demand(const StashNames& settings,std::set<std::string>& ids) const;
    std::map<std::string,Progress> progress;
    std::string complete(Changes& changes);
    bool pending_link(const std::string& id) const;
    std::vector<NoteTitle> note_titles() const;
    bool append_embed(int noteId, const std::string& section, const std::string& displayName, Changes& changes);
    bool draw(const Status& status, Changes& changes, const stash::Icons& skin,
              const EmbedCallbacks& callbacks = {});
    void flush(Changes& changes);
private:
    void list(float size);
    void editor(Note& n, float size, const EmbedCallbacks& callbacks);
    void body(Note& n, float width, float height, float size, const EmbedCallbacks& callbacks);
    bool publish(Changes& changes, bool immediate);
    struct PendingMove {
        int sourceNote = 0, sourceIndex = -1, targetNote = 0;
        size_t targetOffset = 0;
    };
    void select(int id);
    void choose_first();
    void character(unsigned vk, unsigned sc, HKL layout);
    Book book_;
    std::string snapshot_;
    char query_[257]{};
    bool archived_ = false, confirm_ = false, full_ = false;
    bool changed_ = false, immediate_ = false, edited_ = false, focusTitle_ = false;
    std::optional<PendingMove> pendingMove_;
    uint32_t ticket_ = 0;
    double pasteWarningUntil_ = 0;
    BYTE keys_[256]{};
    HKL layout_ = nullptr;
    unsigned repeat_ = 0, scan_ = 0;
    uint64_t nextRepeat_ = 0;
};
} // namespace notes
