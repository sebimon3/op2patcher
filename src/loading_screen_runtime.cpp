#include "loading_screen.h"
#include "diagnostics.h"
#include "loading_draw.h"
#include "notes_font.h"
#include <atomic>
#include <cfenv>
#include <new>

namespace {
using namespace loading;
std::atomic<bool> claimed{};
uintptr_t engine,game,core;
DWORD owner;
bool notesFont;
template<class T> T read(uintptr_t address) { return *reinterpret_cast<const T*>(address); }
template<class T> T native(Slot slot) {
    return reinterpret_cast<T>((slot>=Background ? engine : game)+sites[slot].target);
}
bool local() { return GetCurrentThreadId()==owner; }
uintptr_t app() { return read<uintptr_t>(engine+0x14b380); }
Device* display() { return read<Device*>(engine+0x14b900); }

struct Screen {
    Activity log;
    Picture picture;
    bool bar{};
};
// Explicit lifetime: never release D3D objects from a DLL detach callback.
alignas(Screen) unsigned char storage[sizeof(Screen)];
Screen* screen{};
thread_local Redraw* capture{};

void clear() {
    if (capture) capture->failed=true;
    if (screen) screen->~Screen();
    screen=nullptr;
}
void begin(void* font,const char* name,unsigned flags) {
    if (local()) {
        clear();
        screen=new(storage) Screen{};
    }
    native<decltype(&begin)>(Begin)(font,name,flags);
}
void destroy(void* shader) {
    if (local()) clear();
    native<decltype(&destroy)>(Destroy)(shader);
}
void title(const char* operation) {
    if (local() && screen && app())
        screen->log.title(operation,reinterpret_cast<const char*>(app()+0x10),read<unsigned>(app()+0x138));
    reinterpret_cast<void(*)(const char*)>(core+0x34cb0)(operation);
}

bool save(void* manager,const char* path) {
    auto load=native<decltype(&save)>(Save);
    if (!local() || !screen || capture) {
        if (capture) capture->failed=true;
        return load(manager,path);
    }
    Redraw frame;
    struct Scope {
        explicit Scope(Redraw& f) { capture=&f; }
        ~Scope() { capture=nullptr; }
    } scope(frame);
    diagnostics::Timer timer(diagnostics::RestoreSave);
    return load(manager,path);
}

void progress(Step step,const char* label) {
    if (capture && screen) {
        diagnostics::mark(diagnostics::Loading, unsigned(step));
        screen->log.begin(step,label);
    }
}
template<Slot slot> void section(void* self,void* reader) {
    if constexpr (slot==Variables) progress(Step::Variables,"Restoring key-value pairs");
    if constexpr (slot==Objects) progress(Step::Objects,"Rebuilding saved objects");
    if constexpr (slot==Slots) progress(Step::Slots,"Restoring quick slots");
    if constexpr (slot==Queues) progress(Step::Queues,"Restoring pre-random queues");
    native<void(*)(void*,void*)>(slot)(self,reader);
}
void spawns(void* self,void* reader,const char* name) {
    progress(Step::Spawns,"Loading spawn points");
    native<decltype(&spawns)>(Spawns)(self,reader,name);
}
template<Step step> unsigned count(void* reader) {
    const unsigned n=reinterpret_cast<unsigned(*)(void*)>(core+0xe550)(reader);
    if (capture && screen && screen->log.size && screen->log.current().step==step)
        screen->log.current().total=n;
    return n;
}
void completed(Step step,const char* label) {
    if (!capture || !screen) return;
    auto& log=screen->log;
    if (!log.size || log.current().step!=step) log.begin(step,label);
    const auto n=++log.current().done;
    auto& f=*capture;
    if ((n&127) || !f.ready || f.failed || GetTickCount64()<f.next) return;
    // Outside engine Begin/End only; don't advance dwFrame or PreCache. Any
    // failed device check disables further supplemental draws for this load.
    if (display()!=f.device || read<unsigned>(engine+0x14b408) ||
        read<unsigned>(engine+0x14ad44) || read<unsigned>(engine+0x14b5dc) ||
        !app() || !read<unsigned>(app()+0x13c)) {
        f.failed=true;
        return;
    }
    std::fenv_t env;
    if (std::fegetenv(&env)) return;
    f.ready=false;
    if (!f.present(log)) f.failed=true;
    std::fesetenv(&env);
    f.next=GetTickCount64()+67;
    f.ready=true;
}
void vertex(void* graph,void* object,void* id) {
    native<decltype(&vertex)>(Vertex)(graph,object,id);
    completed(Step::Spawns,"Loading spawn points");
}
void add(void* registry,void* object) {
    native<decltype(&add)>(Add)(registry,object);
    completed(Step::Objects,"Rebuilding saved objects");
}
template<Slot slot> void* advance(void* iterator) {
    auto* result=native<void*(*)(void*)>(slot)(iterator);
    if constexpr (slot==Link) completed(Step::Link,"Linking objects to ALife");
    else completed(Step::Register,"Running on_register");
    return result;
}

template<Slot slot> HRESULT artwork(Device* d,D3DPRIMITIVETYPE type,INT base,UINT min,
                                    UINT vertices,UINT start,UINT primitives) {
    const auto stock=[&] { return d->DrawIndexedPrimitive(type,base,min,vertices,start,primitives); };
    if (!local() || !screen || display()!=d || type!=D3DPT_TRIANGLELIST ||
        min || vertices!=4 || start || primitives!=2) return stock();
    if constexpr (slot==Background) {
        screen->bar=false;
        if (capture) {
            capture->ready=false;
            capture->bar={};
        }
        // Device::End decrements before drawing, including on the last frame.
        if (read<unsigned>(engine+0x14ad44))
            screen->log.warm(read<unsigned>(engine+0x14b5dc),read<unsigned>(engine+0x14b5e0));
    }
    return screen->picture.submit(*d,slot==Logo,stock);
}

bool layout(Layout& l,uintptr_t font) {
    if (!app() || !font || read<uintptr_t>(app()+0x160)!=font) return false;
    l.width=float(read<unsigned>(engine+0x14b5e4));
    l.height=float(read<unsigned>(engine+0x14b5e8));
    l.x=read<float>(engine+0x14ad38);
    l.y=read<float>(engine+0x14ad34);
    l.line=read<float>(font+0x40);
    const auto* map=read<const Glyph*>(font+0x38);
    if (!map || !(l.width>=640 && l.height>=480 && l.line>=8 && l.line<=48 &&
        l.x>=0 && l.x<l.width && l.y>=0 && l.y<l.bottom()-2*l.line-22)) return false;
    // The simple font has one entry for each unsigned byte. Multibyte fonts
    // have a separate layout/advance path; leave those entirely native.
    if (read<unsigned>(font+0x7c)&8) return false;
    for (unsigned i=32;i<std::size(l.glyph);++i) {
        const auto g=map[i];
        if (!(g.width>=0 && g.width<=64 && g.x>=0 && g.y>=0)) return false;
        l.glyph[i]=g;
    }
    return l.glyph['A'].width>0 && l.measure("REGISTER")<l.span()/6;
}
HRESULT strip(Device* d,D3DPRIMITIVETYPE type,UINT start,UINT primitives) {
    if (local() && screen && screen->log.size && display()==d && type==D3DPT_TRIANGLESTRIP &&
        primitives==80 && app()) {
        Layout l;
        Art bar;
        if (layout(l,read<uintptr_t>(app()+0x160)) && target(*d,l) && bar.capture(*d) &&
            scoped(*d,[&](Canvas& c){ return c.strip(l,screen->log,bar.image.Get()); })) {
            screen->bar=true;
            if (capture) capture->bar=std::move(bar);
            return D3D_OK;
        }
        if (capture) capture->failed=true;
    }
    return d->DrawPrimitive(type,start,primitives);
}
void font(void* object) {
    const auto flush=(*reinterpret_cast<void(***)(void*)>(object))[0];
    if (!local() || !display()) return flush(object);
    // Notes alone observes only this one stock call. In combined mode the
    // same flush also draws the enhanced labels. Never submit the font twice.
    const auto submit = [&] {
        flush(object);
        if (notesFont && app() && read<void*>(app()+0x160)==object && display() &&
            read<uintptr_t>(uintptr_t(object))==engine+0xef010 &&
            uintptr_t(flush)==engine+0xac340)
            notes::capture_body_font(*display(),static_cast<const BYTE*>(object));
    };
    if (!screen) return submit();
    auto& s=*screen;
    Layout l;
    if (!s.log.size || !layout(l,reinterpret_cast<uintptr_t>(object))) return submit();
    const auto color=reinterpret_cast<void(*)(void*,Color)>(engine+0x2e40);
    const auto out=reinterpret_cast<void(*)(void*,float,float,const char*,...)>(engine+0xaadc0);
    reinterpret_cast<void(*)(void*)>(engine+0x2f70)(object);
    l.lettering(s.log,s.bar,[&](float x,float y,Color ink,const char* line) {
        color(object,ink);
        out(object,x,y,"%s",line);
    });
    color(object,ivory);
    submit();
    if (!capture || capture->failed || s.picture.disabled || !s.picture.base.image ||
        s.picture.owner!=display()) return;
    auto& f=*capture;
    f.device=display();
    if (!f.font.capture(*f.device) || f.font.info.Width!=read<unsigned>(uintptr_t(object)+0x10) ||
        f.font.info.Height!=read<unsigned>(uintptr_t(object)+0x14)) return;
    for (const auto& g:l.glyph)
        if (g.width && (g.x+g.width>f.font.info.Width || g.y+l.line>f.font.info.Height)) return;
    f.layout=l;
    f.background=s.picture.base;
    f.logo=s.picture.overlay;
    f.next=GetTickCount64()+67;
    f.ready=true;
}

bool valid(const Request& r) {
    if (r.size!=sizeof(r) || r.version!=2 || !r.thread || !r.features || (r.features & ~(Enhanced | NotesFont)) ||
        !r.engine || !r.game || !r.core || r.engine!=uintptr_t(GetModuleHandleW(nullptr)) ||
        r.game!=uintptr_t(GetModuleHandleW(L"xrGame.dll")) || r.core!=uintptr_t(GetModuleHandleW(L"xrCore.dll")) ||
        read<uintptr_t>(r.engine+sites[Title].target)!=r.core+0x34cb0 ||
        read<uintptr_t>(r.game+sites[ObjectCount].target)!=r.core+0xe550) return false;
    for (unsigned i=0;i<Count;++i) {
        auto p=r.slots[i];
        if (!r.needs(i)) {
            if (p) return false;
            continue;
        }
        MEMORY_BASIC_INFORMATION m{};
        if (!p || p%alignof(void*) || !VirtualQuery(reinterpret_cast<void*>(p),&m,sizeof(m)) ||
            m.Type!=MEM_PRIVATE || m.State!=MEM_COMMIT || m.Protect!=PAGE_READWRITE || read<uintptr_t>(p))
            return false;
        for (unsigned j=0;j<i;++j) if (r.slots[j]==p) return false;
    }
    return true;
}
} // namespace

extern "C" __declspec(dllexport) DWORD WINAPI InitializeLoadingScreen(const loading::Request* r) {
    if (!r || !valid(*r) || claimed.exchange(true)) return 0;
    engine=r->engine;
    game=r->game;
    core=r->core;
    owner=r->thread;
    notesFont=(r->features & NotesFont)!=0;
    void* hooks[] = {
        (void*)title, (void*)save, (void*)section<Variables>, (void*)spawns,
        (void*)count<Step::Spawns>, (void*)vertex, (void*)section<Objects>,
        (void*)count<Step::Objects>, (void*)add, (void*)advance<Link>,
        (void*)section<Slots>, (void*)section<Queues>, (void*)advance<Registered>,
        (void*)artwork<Background>, (void*)artwork<Logo>, (void*)strip, (void*)font,
        (void*)begin, (void*)destroy
    };
    static_assert(std::size(hooks)==Count);
    for (unsigned i=0;i<Count;++i)
        if (r->needs(i)) InterlockedExchangePointer(reinterpret_cast<void* volatile*>(r->slots[i]),hooks[i]);
    return initialized;
}
