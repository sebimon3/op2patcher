#include "notes_font.h"
#include "wiki_pda.h"
#include "imgui_internal.h"
#include <wrl/client.h>
#include <algorithm>
#include <atomic>

namespace notes {
namespace {
// Written only on the loading thread, immutable once an atlas can refer to it.
Font body;
std::atomic<bool> bodyReady{};
// Some renderer configurations retain block compression for UI textures.
BYTE coverage(const D3DLOCKED_RECT& bits, D3DFORMAT format, int x, int y) {
    const auto* base = static_cast<const BYTE*>(bits.pBits);
    if (format==D3DFMT_A8R8G8B8 || format==D3DFMT_A8B8G8R8)
        return base[y*bits.Pitch+x*4+3];
    if (format==D3DFMT_A8) return base[y*bits.Pitch+x];
    if (format==D3DFMT_A4R4G4B4) return (base[y*bits.Pitch+x*2+1]>>4)*17;
    const auto block = base+(y/4)*bits.Pitch+(x/4)*16;
    const int pixel = 4*(y%4)+x%4;
    if (format==D3DFMT_DXT3) return ((block[pixel/2]>>(4*(pixel%2)))&15)*17;
    const int a = block[0], b = block[1];
    const int i = int((wiki::Pda::get<uint64_t>(block,0)>>(16+3*pixel))&7);
    if (i<2) return block[i];
    if (a<=b && i>=6) return i==6 ? 0 : 255;
    const int n = a>b ? 7 : 5;
    return BYTE(((n-i+1)*a+(i-1)*b)/n);
}

int glyph_index(ImFontAtlas*, ImFontConfig* src, ImWchar c) {
    const auto& f = *static_cast<const Font*>(src->FontData);
    // The pinned single-byte UI font uses the Windows-1251 layout.
    int index = c>=32 && c<127 ? c : 0;
    if (c>=128) {
        wchar_t wc = wchar_t(c);
        char ch = 0;
        BOOL missing = FALSE;
        if (WideCharToMultiByte(1251,WC_NO_BEST_FIT_CHARS,&wc,1,&ch,1,nullptr,&missing)==1 && !missing)
            index = static_cast<unsigned char>(ch);
    }
    return f.map[index].width>0 ? index : 0;
}

bool load_glyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, int i,
                ImFontGlyph* glyph, float* advance) {
    const auto& f = *static_cast<const Font*>(src->FontData);
    if (i<32 || i>255) return false;
    const auto g = f.map[i];
    const float width = g.width*baked->Size/f.line;
    if (advance) { *advance = width; return true; }
    glyph->AdvanceX = width;
    if (i==32) return true;
    const auto id = ImFontAtlasPackAddRect(atlas,int(g.width),f.line);
    if (id==ImFontAtlasRectId_Invalid) return false;
    glyph->X0 = glyph->Y0 = 0;
    glyph->X1 = width;
    glyph->Y1 = baked->Size;
    glyph->Visible = true;
    glyph->PackId = id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas,baked,src,glyph,ImFontAtlasPackGetRect(atlas,id),
        f.alpha.data()+int(g.y)*f.pitch+int(g.x),ImTextureFormat_Alpha8,f.pitch);
    return true;
}
} // namespace

void capture_body_font(IDirect3DDevice9& device, const BYTE* font) noexcept {
    if (bodyReady.load(std::memory_order_relaxed)) return;
    try {
        body.capture(device,font);
        if (!body.alpha.empty()) bodyReady.store(true,std::memory_order_release);
    } catch (...) {} // Leave native loading alone and allow a later draw to retry.
}

ImFont* install_body_font() {
    if (bodyReady.load(std::memory_order_acquire)) return body.install();
    // The fallback registers no pointer to the empty source.
    return Font{}.install();
}

void Font::capture(IDirect3DDevice9& device, const BYTE* font) {
    using wiki::Pda;
    if (!alpha.empty() || !font || (Pda::get<unsigned>(font,0x7c)&8)) return;
    const auto h = Pda::get<float>(font,0x40);
    const auto* coords = Pda::get<const Glyph*>(font,0x38);
    if (!coords || !(h>=8 && h<=64 && h==std::floor(h))) return;
    Microsoft::WRL::ComPtr<IDirect3DBaseTexture9> base;
    Microsoft::WRL::ComPtr<IDirect3DTexture9> texture;
    D3DSURFACE_DESC info{};
    if (FAILED(device.GetTexture(0,&base)) || !base || FAILED(base.As(&texture)) ||
        FAILED(texture->GetLevelDesc(0,&info)) || info.Pool!=D3DPOOL_MANAGED || info.Usage ||
        info.Width!=Pda::get<UINT>(font,0x10) || info.Height!=Pda::get<UINT>(font,0x14) ||
        info.Width>1024 || info.Height>1024) return;
    if (info.Format!=D3DFMT_A8R8G8B8 && info.Format!=D3DFMT_A8B8G8R8 && info.Format!=D3DFMT_A8 &&
        info.Format!=D3DFMT_A4R4G4B4 && info.Format!=D3DFMT_DXT3 && info.Format!=D3DFMT_DXT5) return;
    for (int i=32; i<256; ++i) {
        const auto g = coords[i];
        if (!(g.width>=0 && g.width<=96 && g.x>=0 && g.y>=0 &&
              g.x+g.width<=info.Width && g.y+h<=info.Height && g.width==std::floor(g.width))) return;
        map[i] = g;
    }
    if (!map['A'].width || !map[' '].width || !map['?'].width) return;
    pitch = int(info.Width);
    line = int(h);
    std::vector<BYTE> pixels(info.Width*info.Height);
    D3DLOCKED_RECT bits{};
    if (FAILED(texture->LockRect(0,&bits,nullptr,D3DLOCK_READONLY))) return;
    for (int y=0; y<int(info.Height); ++y)
        for (int x=0; x<pitch; ++x) pixels[y*pitch+x] = coverage(bits,info.Format,x,y);
    texture->UnlockRect(0);
    const auto a = map['A'];
    int ink = 0;
    for (int y=0; y<line; ++y)
        for (int x=0; x<a.width; ++x) ink += pixels[(int(a.y)+y)*pitch+int(a.x)+x]>64;
    if (ink>1 && ink<line*a.width) alpha.swap(pixels);
}

ImFont* Font::install() {
    auto* atlas = ImGui::GetIO().Fonts;
    if (atlas->Fonts.empty()) atlas->AddFontDefault();
    ImFont* result = nullptr;
    if (!alpha.empty()) {
        static const ImFontLoader loader = [] {
            ImFontLoader l;
            l.Name = "PDA";
            l.FontSrcGetGlyphIndexFromCodepoint = glyph_index;
            l.FontBakedLoadGlyph = load_glyph;
            l.FontBakedInit = [](ImFontAtlas*,ImFontConfig*,ImFontBaked* b,void*) {
                b->Ascent = b->Size*.8f;
                b->Descent = b->Ascent-b->Size;
                return true;
            };
            return l;
        }();
        ImFontConfig cfg;
        cfg.FontLoader = &loader;
        cfg.FontData = this;
        cfg.FontDataOwnedByAtlas = false;
        cfg.SizePixels = float(line);
        result = atlas->AddFont(&cfg);
    }
    // Missing glyphs and unsupported native font formats use the system face.
    char path[MAX_PATH]{};
    const auto n = GetWindowsDirectoryA(path,MAX_PATH);
    if (n && n<MAX_PATH-24) {
        strcat_s(path,"\\Fonts\\segoeui.ttf");
        ImFontConfig cfg;
        cfg.MergeMode = result!=nullptr;
        if (GetFileAttributesA(path)!=INVALID_FILE_ATTRIBUTES) {
            auto* fallback = atlas->AddFontFromFileTTF(path,result ? float(line) : 18.f,&cfg);
            if (!result) result = fallback;
        }
    }
    return result ? result : atlas->Fonts[0];
}
} // namespace notes
