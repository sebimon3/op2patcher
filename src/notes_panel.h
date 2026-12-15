#pragma once

#include "notes_book.h"
#include "notes_channel.h"
#include "notes_font.h"

namespace stash { class Icons; }
namespace notes {
class Panel {
public:
    Font font;
    ImFont* face = nullptr;
    ImFont* heading = nullptr;
    void key(unsigned scan, bool down, HKL layout, uint64_t now);
    void reset_keys();
    void prepare(uint64_t now);
    bool draw(const Status& status, Changes& changes, const stash::Icons& skin);
    void flush(Changes& changes);
private:
    void list(float size);
    void editor(Note& n, float size);
    void select(int id);
    void choose_first();
    void character(unsigned vk, unsigned sc, HKL layout);
    Book book_;
    std::string snapshot_;
    char query_[257]{};
    bool archived_ = false, confirm_ = false, full_ = false;
    bool changed_ = false, immediate_ = false, edited_ = false, focusTitle_ = false;
    uint32_t ticket_ = 0;
    double pasteWarningUntil_ = 0;
    BYTE keys_[256]{};
    HKL layout_ = nullptr;
    unsigned repeat_ = 0, scan_ = 0;
    uint64_t nextRepeat_ = 0;
};
} // namespace notes
