#pragma once

#include "loading_activity.h"
#include "crosshair_fallback_render.h"
#include <wrl/client.h>
#include <cmath>

namespace loading {
using Device = IDirect3DDevice9;
using Texture = IDirect3DTexture9;
template<class T> using Ref = Microsoft::WRL::ComPtr<T>;
using Color = D3DCOLOR;
constexpr Color ivory = 0xffefe7dc, amber = 0xffffbf59, outline = 0xe610100e;

struct Glyph { float x,y,width; };
struct Layout {
    float width{}, height{}, x{}, y{}, line{};
    Glyph glyph[256]{};
    float span() const { return std::min(width*.78f,std::max(600.f,width*.51f)); }
    float bottom() const { return height - std::max(height*.045f,21.f); }
    float measure(const char* text) const {
        float w = 0;
        for (; *text; ++text) w += glyph[static_cast<unsigned char>(*text)].width;
        return w;
    }
    template<class Print>
    void lettering(const Activity& log, bool bar, Print print) const {
        const auto step = line+2;
        const auto limit = std::clamp(int((bottom()-line-22-y)/step),1,12);
        const auto shown = std::min(log.size,unsigned(limit));
        for (unsigned i=0; i<shown; ++i) {
            char text[176];
            log.lines[log.size-shown+i].format(text);
            // Some loading pictures put a pale sky directly behind the log.
            // Use the same one-pixel font outline on native and extra draws.
            const float top=y+i*step;
            if (x>=1) print(x-1,top,outline,text);
            print(x+1,top,outline,text);
            if (top>=1) print(x,top-1,outline,text);
            print(x,top+1,outline,text);
            print(x,top,i+1==shown ? amber : ivory,text);
        }
        if (bar) for (unsigned i=0; i<6; ++i) {
            const auto* label = log.label(i);
            const float center = width/2 + (float(i)-2.5f)*span()/6;
            print(std::floor(center-measure(label)/2),bottom()-line-7,
                i==log.segment() ? amber : i<log.segment() ? ivory : 0xffadae9c,label);
        }
    }
};

struct Art {
    Ref<Texture> image;
    D3DSURFACE_DESC info{};
    bool capture(Device& device) {
        image.Reset();
        Ref<IDirect3DBaseTexture9> base;
        Ref<Texture> texture;
        if (FAILED(device.GetTexture(0,&base)) || !base || base->GetType()!=D3DRTYPE_TEXTURE ||
            FAILED(base.As(&texture)) || FAILED(texture->GetLevelDesc(0,&info)) ||
            info.Pool!=D3DPOOL_MANAGED || info.Usage || !info.Width || !info.Height) return false;
        image = std::move(texture);
        return true;
    }
};

// Hold just the first displayed layers, not a copy of the backbuffer. A late
// Level_Set must still run (it also selects the level filesystem alias).
struct Picture {
    Device* owner{};
    Art base,overlay;
    bool disabled{};

    template<class Draw> HRESULT submit(Device& d,bool upper,Draw draw) {
        if (disabled) return draw();
        if (!owner && !upper) owner=&d;
        if (owner!=&d) { disabled=true; return draw(); }
        auto& layer=upper ? overlay : base;
        // A second background starts a new draw even if the native font or
        // progress bar pass was skipped. Remember absence of a first logo.
        if (!upper && base.image) firstDraw=false;
        if (firstDraw) {
            if (!layer.capture(d)) disabled=true;
            const auto hr=draw();
            if (FAILED(hr)) disabled=true;
            return hr;
        }
        if (upper && !overlay.image) return D3D_OK;
        Ref<IDirect3DBaseTexture9> current;
        if (!layer.image || FAILED(d.GetTexture(0,&current)) || !current) {
            disabled=true;
            return draw();
        }
        if (current.Get()==layer.image.Get()) return draw();
        if (FAILED(d.SetTexture(0,layer.image.Get()))) { disabled=true; return draw(); }
        const auto hr=draw();
        if (FAILED(d.SetTexture(0,current.Get())) && FAILED(d.SetTexture(0,current.Get()))) {
            disabled=true;
            return D3DERR_INVALIDCALL;
        }
        return hr;
    }
private:
    bool firstDraw=true;
};

struct Canvas {
    Device& device;
    struct Point { float x,y,z,rhw; Color color; float u,v; };
    Point data[6*64];
    unsigned used = 0;
    bool good = true;
    bool flush() {
        if (used && good) good = SUCCEEDED(device.DrawPrimitiveUP(D3DPT_TRIANGLELIST,used/3,data,sizeof(Point)));
        used = 0;
        return good;
    }
    bool bind(Texture* image, bool opaque = false) {
        if (!flush()) return false;
        good = crosshairfallback::set_draw_state(device,image) &&
            SUCCEEDED(device.SetRenderState(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA)) &&
            SUCCEEDED(device.SetRenderState(D3DRS_ALPHABLENDENABLE,!opaque));
        return good;
    }
    void quad(float x,float y,float w,float h,Color c,float u=0,float v=0,float s=1,float t=1) {
        if (used==std::size(data)) flush();
        if (!good) return;
        x-=.5f; y-=.5f;
        const Point a{x,y,0,1,c,u,v}, b{x+w,y,0,1,c,s,v};
        const Point d{x,y+h,0,1,c,u,t}, e{x+w,y+h,0,1,c,s,t};
        data[used++]=a; data[used++]=b; data[used++]=d;
        data[used++]=d; data[used++]=b; data[used++]=e;
    }
    void artwork(const Layout& l) {
        // X-Ray scales (-0.5,-0.5)..(1024,768) with the reference canvas.
        // Undo quad's screen-space half pixel before applying that offset.
        const float dx=l.width/2048, dy=l.height/1536;
        quad(.5f-dx,.5f-dy,l.width+dx,l.height+dy,0xffffffff);
    }
    bool strip(const Layout& l,const Activity& log,Texture* texture) {
        if (!bind(nullptr)) return false;
        const float span=l.span(), x=(l.width-span)/2, y=l.bottom(), pitch=span/6;
        const float h=std::clamp(l.height/80,8.f,18.f);
        const float top=y-l.line-11;
        quad(x-11,top-1,span+22,y+h-top+10,0xdf817762);
        quad(x-10,top,span+20,y+h-top+8,0xf0161713);
        for (unsigned i=0;i<6;++i) {
            const float left=x+i*pitch+2, w=pitch-4, fill=log.fill(i)*w;
            quad(left,y,w,h,0xff3d3c31);
            if (fill>0) {
                quad(left,y,fill,h,0xffbb681b);
                quad(left,y+1,fill,h*.55f,0xffeca339);
            }
            if (i==log.segment()) {
                quad(left,y-2,w,1,amber);
                quad(left+fill-1,y-2,2,h+4,0xffffe8ae);
            }
        }
        // The game's own weathered progress texture spans the six sections.
        if (!bind(texture)) return false;
        for (unsigned i=0;i<6;++i)
            quad(x+i*pitch+2,y,pitch-4,h,i<=log.segment()?0x65ffffff:0x28ffffff,
                 i/6.f,0,(i+1)/6.f,1);
        return flush();
    }
    void text(const Layout& l,const Art& font,float x,float y,Color color,const char* s) {
        x=std::floor(x);
        y=std::floor(y);
        for (; *s; ++s) {
            const auto ch=static_cast<unsigned char>(*s);
            if (ch<32) return;
            const auto& g=l.glyph[ch];
            if (x+g.width>l.width || y+l.line>l.height) return;
            if (ch!=' ' && g.width>0)
                quad(x,y,g.width,l.line,color,g.x/font.info.Width,g.y/font.info.Height,
                    (g.x+g.width)/font.info.Width,(g.y+l.line)/font.info.Height);
            x+=g.width;
        }
    }
};

inline bool target(Device& device,const Layout& l) {
    Ref<IDirect3DSurface9> back,rt;
    D3DVIEWPORT9 v{};
    D3DSURFACE_DESC d{};
    return SUCCEEDED(device.GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&back)) && back &&
        SUCCEEDED(device.GetRenderTarget(0,&rt)) && rt.Get()==back.Get() &&
        SUCCEEDED(back->GetDesc(&d)) && d.Width==l.width && d.Height==l.height &&
        SUCCEEDED(device.GetViewport(&v)) && !v.X && !v.Y && v.Width==d.Width && v.Height==d.Height;
}

template<class Draw> bool scoped(Device& device,Draw draw) {
    Ref<IDirect3DStateBlock9> state;
    if (FAILED(device.CreateStateBlock(D3DSBT_ALL,&state)) || !state) return false;
    Canvas canvas{device};
    const bool ok=draw(canvas) && canvas.flush();
    const bool restored=SUCCEEDED(state->Apply()) || SUCCEEDED(state->Apply());
    return ok && restored;
}

// Stack-owned for one synchronous ALife load. No borrowed font, vertex buffer,
// backbuffer or default-pool resources survive a native drawing callback.
struct Redraw {
    Layout layout;
    Art background,logo,bar,font;
    Device* device{};
    bool ready{}, failed{};
    ULONGLONG next{};

    bool present(const Activity& log) {
        auto& d=*device;
        const auto& l=layout;
        if (d.TestCooperativeLevel()!=D3D_OK || !target(d,l) || FAILED(d.BeginScene())) return false;
        const bool ok=scoped(d,[&](Canvas& c) {
            if (!c.bind(background.image.Get(),true)) return false;
            c.artwork(l);
            if (logo.image) {
                if (!c.bind(logo.image.Get())) return false;
                c.artwork(l);
            }
            if (bar.image && !c.strip(l,log,bar.image.Get())) return false;
            if (!c.bind(font.image.Get())) return false;
            l.lettering(log,bar.image!=nullptr,[&](float x,float y,Color color,const char* s) {
                c.text(l,font,x,y,color,s);
            });
            return true;
        });
        const HRESULT end=d.EndScene();
        return ok && SUCCEEDED(end) && d.Present(nullptr,nullptr,nullptr,nullptr)==D3D_OK;
    }
};
} // namespace loading
