#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_client.h"
#include "include/cef_parser.h"
#include "include/cef_sandbox_win.h"
#include "wiki_channel.h"
#include <algorithm>
#include <string>

namespace {
using namespace wiki;
bool standardUser() {
    BYTE admin[SECURITY_MAX_SID_SIZE]{};
    DWORD size = sizeof(admin);
    BOOL member = TRUE;
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin, &size) ||
        !CheckTokenMembership(nullptr, admin, &member) || member) return false;
    alignas(TOKEN_MANDATORY_LABEL) BYTE storage[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE]{};
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenIntegrityLevel, storage, sizeof(storage), &size))
        return false;
    const auto sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(storage)->Label.Sid;
    return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid)-1) == SECURITY_MANDATORY_MEDIUM_RID;
}
using Browser = CefRefPtr<CefBrowser>;
using Frame = CefRefPtr<CefFrame>;
using Request = CefRefPtr<CefRequest>;

// Keep article markup, images, attribution and navigation. Provide a plain
// same-site search form independent of Fandom's cross-site account widgets.
constexpr char readerLayout[] = R"js((()=>{
    if (!document.body || document.getElementById('op2-search')) return;
    const style=document.createElement('style');
    style.textContent=`
      .global-navigation, .global-top-navigation, .fandom-sticky-header,
      .top-ads-container, .ad-slot-placeholder, .ad-slot, .bottom-ads-container,
      .featured-video-player-container, #featured-video__player-container,
      .page-side-tools, .page-header__actions, .wikia-bar, #WikiaBar,
      #top_leaderboard, #top_boxad, .notifications-placeholder {display:none!important}
      body {margin:0!important;padding:40px 0 0!important}
      [data-op2-wrap] > :not([data-op2-wrap],[data-op2-page],#op2-search) {display:none!important}
      [data-op2-wrap]:not(body) {display:block!important;position:static!important;
        margin:0!important;padding:0!important;width:100%!important;max-width:none!important;
        min-height:0!important;height:auto!important;transform:none!important}
      [data-op2-page] {display:block!important;margin:0!important;min-height:calc(100vh - 40px)!important}
      [data-op2-page] > :not(.page__main) {display:none!important}
      .page__main {width:auto!important;max-width:none!important;margin:0!important}
      #op2-search {position:fixed;left:0;top:0;width:100%;height:40px;z-index:100000;
        background:#1b201d;display:flex;align-items:center;justify-content:center;gap:12px;
        color:#dfbc76;font:bold 16px Arial;box-shadow:0 2px 6px #0007}
      #op2-search input {width:50%;height:29px;font:16px Arial;padding:0 10px;
        border:1px solid #878b72;border-radius:4px;background:#faf6e9;color:#20221f}
      #op2-search button {font:bold 15px Arial;color:#f5deb3;background:#41483c;
        border:1px solid #999578;padding:4px 16px;border-radius:4px;cursor:pointer}
      html {scroll-padding-top:42px}
    `;
    document.head.append(style);
    const page=document.querySelector('.page__main')?.closest('.page') || document.querySelector('.page__main');
    if (page && page.querySelector('#content, #mw-content-text')) {
        page.setAttribute('data-op2-page','');
        for(let p=page.parentElement;p && p!==document.documentElement;p=p.parentElement)
            p.setAttribute('data-op2-wrap','');
    }
    const form=document.createElement('form');
    form.id='op2-search';
    form.action='https://op-2.fandom.com/wiki/Special:Search';
    form.innerHTML='OP-2 WIKI <input name="query" placeholder="Search this wiki" maxlength="160" autocomplete="off" required><button>Search</button>';
    document.body.append(form);
})())js";

bool allowed(const CefString& url, bool asset = false) {
    CefURLParts parts;
    if (!CefParseURL(url, parts) || CefString(&parts.scheme) != "https" ||
        parts.username.length || parts.password.length ||
        (parts.port.length && CefString(&parts.port) != "443")) return false;
    const auto host = CefString(&parts.host).ToString();
    return host == "op-2.fandom.com" || (asset && (host == "static.wikia.nocookie.net" ||
        host == "static.wikia.com" || host == "services.fandom.com" || host == "fonts.gstatic.com"));
}

class Reader final : public CefClient, public CefRenderHandler, public CefLifeSpanHandler,
    public CefRequestHandler, public CefResourceRequestHandler, public CefLoadHandler,
    public CefContextMenuHandler, public CefDialogHandler, public CefJSDialogHandler,
    public CefPermissionHandler, public CefDownloadHandler, public CefTask {
public:
    explicit Reader(Page& page) : page_(page) {}
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
    CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }
    CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
    CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
    CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
    void GetViewRect(Browser, CefRect& rect) override { rect = CefRect(0, 0, width, height); }
    void OnPaint(Browser, PaintElementType type, const RectList&, const void* src, int w, int h) override {
        if (hidden_ || type != PET_VIEW || w != width || h != height || !src) return;
        if (page_.copying.exchange(1)) {
            missed_ = true;
            return;
        }
        std::memcpy(page_.pixels, src, sizeof(page_.pixels));
        page_.frame.store(1, std::memory_order_release);
        ++page_.paints;
        page_.copying.store(0);
    }
    void OnAfterCreated(Browser browser) override {
        browser_ = browser;
        browser->GetHost()->SetAudioMuted(true);
        preloadUntil_ = GetTickCount64() + 15000;
        Execute();
    }
    void OnRenderProcessTerminated(Browser browser, TerminationStatus, int, const CefString&) override {
        browser->GetHost()->CloseBrowser(true);
    }
    void OnBeforeClose(Browser) override {
        browser_ = nullptr;
        CefQuitMessageLoop();
    }
    void Execute() override {
        if (!browser_) return;
        if (page_.stop.load()) {
            browser_->GetHost()->CloseBrowser(true);
            return;
        }
        updateVisibility();
        if (missed_ && !hidden_ && !page_.copying.load()) {
            missed_ = false;
            browser_->GetHost()->Invalidate(PET_VIEW);
        }
        Event ev{};
        for (unsigned i = 0; i < Page::capacity && page_.pop(ev); ++i) {
            if (session_ != page_.session.load()) updateVisibility();
            if ((session_ & 1) && ev.session == session_) dispatch(ev);
        }
        CefPostDelayedTask(TID_UI, this, hidden_ ? 50 : 16);
    }
    bool OnBeforeBrowse(Browser, Frame frame, Request request, bool, bool) override {
        return !frame->IsMain() || !allowed(request->GetURL());
    }
    CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(Browser, Frame, Request, bool,
        bool, const CefString&, bool&) override { return this; }
    cef_return_value_t OnBeforeResourceLoad(Browser, Frame, Request request, CefRefPtr<CefCallback>) override {
        auto type = request->GetResourceType();
        return type != RT_SUB_FRAME && type != RT_MEDIA &&
            allowed(request->GetURL(), type != RT_MAIN_FRAME) ? RV_CONTINUE : RV_CANCEL;
    }
    bool OnBeforePopup(Browser browser, Frame, int, const CefString& url, const CefString&,
        cef_window_open_disposition_t, bool gesture, const CefPopupFeatures&, CefWindowInfo&,
        CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override {
        if (gesture && allowed(url)) browser->GetMainFrame()->LoadURL(url);
        return true;
    }
    bool OnOpenURLFromTab(Browser browser, Frame, const CefString& url,
        cef_window_open_disposition_t, bool gesture) override {
        if (gesture && allowed(url)) browser->GetMainFrame()->LoadURL(url);
        return true;
    }
    void OnBeforeContextMenu(Browser, Frame, CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel> model) override {
        model->Clear();
    }
    bool CanDownload(Browser, const CefString&, const CefString&) override { return false; }
    bool OnShowPermissionPrompt(Browser, uint64_t, const CefString&, uint32_t,
        CefRefPtr<CefPermissionPromptCallback> cb) override {
        cb->Continue(CEF_PERMISSION_RESULT_DENY);
        return true;
    }
    bool OnFileDialog(Browser, FileDialogMode, const CefString&, const CefString&,
        const std::vector<CefString>&, const std::vector<CefString>&, const std::vector<CefString>&,
        CefRefPtr<CefFileDialogCallback> cb) override {
        cb->Cancel();
        return true;
    }
    bool OnJSDialog(Browser, const CefString&, JSDialogType, const CefString&, const CefString&,
        CefRefPtr<CefJSDialogCallback>, bool& suppress) override {
        suppress = true;
        return false;
    }
    void OnLoadStart(Browser, Frame frame, TransitionType) override {
        if (frame->IsMain()) page_.response.store(0);
    }
    void OnLoadingStateChange(Browser browser, bool loading, bool, bool) override {
        // Back/Forward can restore a fully rendered document without an HTTP
        // load-end status. Use Chromium's entry for that exact document.
        if (loading || page_.response.load() != 0) return;
        const auto entry = browser->GetHost()->GetVisibleNavigationEntry();
        const auto frame = browser->GetMainFrame();
        if (entry && entry->IsValid() && frame && entry->GetURL() == frame->GetURL() &&
            entry->GetHttpStatusCode() > 0)
            OnLoadEnd(browser, frame, entry->GetHttpStatusCode());
    }
    void OnLoadEnd(Browser, Frame frame, int code) override {
        if (!frame->IsMain()) return;
        if (page_.response.load() < 0 && !code) return;
        page_.response.store(code);
        // Let the reader layout and fonts paint before parking the initial page.
        if (!session_) preloadUntil_ = GetTickCount64() + 1000;
        const auto url = frame->GetURL().ToString();
        if (code < 200 || code >= 400 || !allowed(url) || url.size() >= sizeof(page_.current.url)) return;
        strcpy_s(page_.current.url, url.c_str());
        frame->ExecuteJavaScript(readerLayout, url, 0);
        if (url == page_.resume.url && page_.resume.scroll > 0)
            frame->ExecuteJavaScript("window.scrollTo(0," + std::to_string(page_.resume.scroll) + ")", url, 0);
        page_.resume = {};
    }
    void OnLoadError(Browser, Frame frame, ErrorCode error, const CefString&, const CefString&) override {
        if (frame->IsMain() && error != ERR_ABORTED) page_.response.store(error);
    }
    void OnScrollOffsetChanged(Browser, double, double y) override {
        page_.current.scroll = static_cast<int>(std::clamp(y, 0., 10000000.));
    }
private:
    void updateVisibility() {
        const auto session = page_.session.load();
        const bool changed = session != session_;
        const auto host = browser_->GetHost();
        if (changed && (session_ & 1)) {
            host->SendCaptureLostEvent();
            host->SendMouseMoveEvent(CefMouseEvent{}, true);
            host->SetFocus(false);
        }
        session_ = session;
        const bool visible = (session & 1) != 0;
        const bool hide = !visible && (session || GetTickCount64() >= preloadUntil_);
        if (hide != hidden_) {
            hidden_ = hide;
            host->WasHidden(hide);
        }
        if (changed && visible) {
            host->SetFocus(true);
            host->Invalidate(PET_VIEW);
        }
    }

    void dispatch(const Event& ev) {
        const auto host = browser_->GetHost();
        CefMouseEvent mouse;
        mouse.x = ev.x;
        mouse.y = ev.y;
        mouse.modifiers = ev.modifiers;
        switch (ev.action) {
        case Action::Move: host->SendMouseMoveEvent(mouse, ev.value != 0); break;
        case Action::Down:
        case Action::Up: host->SendMouseClickEvent(mouse, MBT_LEFT, ev.action == Action::Up, 1); break;
        case Action::Wheel: host->SendMouseWheelEvent(mouse, 0, ev.value); break;
        case Action::Back: browser_->GoBack(); break;
        case Action::Forward: browser_->GoForward(); break;
        case Action::Reload: browser_->Reload(); break;
        case Action::Home: browser_->GetMainFrame()->LoadURL(home); break;
        case Action::Zoom: host->SetZoomLevel(std::clamp(host->GetZoomLevel() + ev.value * .5, -3., 4.)); break;
        case Action::Key:
        case Action::Text: {
            CefKeyEvent key;
            key.type = ev.action == Action::Text ? KEYEVENT_CHAR : ev.y ? KEYEVENT_KEYUP : KEYEVENT_RAWKEYDOWN;
            key.windows_key_code = ev.value;
            key.native_key_code = ev.x;
            key.modifiers = ev.modifiers;
            host->SendKeyEvent(key);
            break;
        }
        }
    }
    Page& page_;
    Browser browser_;
    uint64_t preloadUntil_ = 0;
    uint32_t session_ = 0;
    bool hidden_ = false;
    bool missed_ = false;
    IMPLEMENT_REFCOUNTING(Reader);
};

class App final : public CefApp, public CefBrowserProcessHandler {
public:
    explicit App(Page& page) : page_(page) {}
    CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
    void OnBeforeCommandLineProcessing(const CefString&, CefRefPtr<CefCommandLine> cmd) override {
        // The parent already lowered and confined this browser. A second
        // Chromium relaunch would lose both the job and the private channel.
        cmd->AppendSwitch("do-not-de-elevate");
        for (auto flag : {"disable-gpu", "disable-extensions", "disable-background-networking",
                          "disable-sync", "disable-component-update", "mute-audio"})
            cmd->AppendSwitch(flag);
        cmd->AppendSwitchWithValue("disk-cache-size", "8388608");
    }
    void OnContextInitialized() override {
        CefWindowInfo info;
        info.SetAsWindowless(nullptr);
        CefBrowserSettings settings;
        settings.windowless_frame_rate = 25;
        settings.javascript_access_clipboard = settings.javascript_dom_paste =
            settings.webgl = settings.javascript_close_windows = STATE_DISABLED;
        page_.resume.url[sizeof(page_.resume.url)-1] = 0;
        if (!CefBrowserHost::CreateBrowser(info, new Reader(page_),
            allowed(page_.resume.url) ? page_.resume.url : home, settings, nullptr, nullptr))
            CefQuitMessageLoop();
    }
private:
    Page& page_;
    IMPLEMENT_REFCOUNTING(App);
};
} // namespace

CEF_BOOTSTRAP_EXPORT int RunConsoleMain(int, char**, void* sandbox, cef_version_info_t*) {
    if (!sandbox) return 10;
    CefMainArgs args(GetModuleHandleW(nullptr));
    const int child = CefExecuteProcess(args, nullptr, sandbox);
    if (child >= 0) return child;
    if (!standardUser()) return 15;
    wchar_t name[64]{}, root[32768]{};
    auto n = GetEnvironmentVariableW(L"OP2_WIKI_CHANNEL", name, _countof(name));
    auto len = GetEnvironmentVariableW(L"OP2_WIKI_ROOT", root, _countof(root));
    if (!n || n >= _countof(name) || !len || len >= _countof(root)) return 11;
    SetEnvironmentVariableW(L"OP2_WIKI_CHANNEL", nullptr);
    HANDLE mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, name);
    if (!mapping) return 12;
    auto* page = static_cast<Page*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Page)));
    CloseHandle(mapping);
    if (!page || page->protocol != version) return 13;
    CefSettings settings;
    settings.windowless_rendering_enabled = true;
    settings.command_line_args_disabled = true;
    settings.log_severity = LOGSEVERITY_DISABLE;
    CefString(&settings.log_file) = std::wstring(root) + L"\\cef.log";
    CefString(&settings.locale) = "en-US";
    CefString(&settings.root_cache_path) = root;
    if (!CefInitialize(args, settings, new App(*page), sandbox)) return 1000+CefGetExitCode();
    CefRunMessageLoop();
    CefShutdown();
    UnmapViewOfFile(page);
    return 0;
}
