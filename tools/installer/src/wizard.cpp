#include "wizard.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>

#include <windows.h>

#include <commctrl.h>

namespace keel::installer {
namespace {

constexpr wchar_t kClassName[] = L"KeelSetupWindow";
constexpr UINT kStatusMessage = WM_APP + 1;   ///< lParam: a std::wstring* the window deletes
constexpr UINT kProgressMessage = WM_APP + 2; ///< wParam: permille
constexpr UINT kInUseMessage = WM_APP + 3;    ///< lParam: an InUseQuestion*, answered in place (sent, not posted)
constexpr UINT kDoneMessage = WM_APP + 4;     ///< lParam: an EngineResult* the window takes

constexpr int kIdBack = 100;
constexpr int kIdAccept = 101;
constexpr int kIdComponent = 200; ///< + the component's index

struct InUseQuestion {
    std::wstring path;
    InUse answer = InUse::Cancel;
};

/// Reports the engine's work to the window from the worker thread.
class WindowObserver final : public Observer {
public:
    explicit WindowObserver(HWND window) noexcept : window_(window) {}
    void status(std::wstring_view text) override { PostMessageW(window_, kStatusMessage, 0, reinterpret_cast<LPARAM>(new std::wstring(text))); }
    void progress(std::uint64_t done, std::uint64_t total) override {
        PostMessageW(window_, kProgressMessage, static_cast<WPARAM>(total == 0 ? 1000 : done * 1000 / total), 0);
    }
    bool cancelled() override { return cancel.load(std::memory_order_relaxed); }
    InUse fileInUse(std::wstring_view path) override {
        InUseQuestion question{std::wstring(path)};
        SendMessageW(window_, kInUseMessage, 0, reinterpret_cast<LPARAM>(&question));
        return question.answer;
    }
    std::atomic<bool> cancel{false};

private:
    HWND window_;
};

enum class Page : std::uint8_t { Welcome, License, Components, Progress, Finish };

class Wizard {
public:
    enum class Kind : std::uint8_t { Install, Uninstall };

    Wizard(Kind kind, const Environment& environment, Log& log) : kind_(kind), environment_(&environment), log_(&log) {}

    // What an installation needs.
    const Manifest* manifest = nullptr;
    std::span<const std::uint8_t> payload;
    std::vector<bool> selected;
    bool allowDowngrade = false;
    // What an uninstallation needs.
    const InstallRecord* record = nullptr;
    std::wstring productDirectory;

    int run() {
        INITCOMMONCONTROLSEX controls{sizeof controls, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        registerClass();
        dpi_ = GetDpiForSystem();
        makeFonts();
        const std::wstring title = productTitle() + (kind_ == Kind::Install ? L" Setup" : L" Uninstall");
        RECT frame{0, 0, scaled(560), scaled(400)};
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi_);
        window_ = CreateWindowExW(0, kClassName, title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left,
                                  frame.bottom - frame.top, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (window_ == nullptr) {
            showError(L"Could not open the Setup window.");
            return kExitFailure;
        }
        createControls();
        showPage(Page::Welcome);
        ShowWindow(window_, SW_SHOWNORMAL);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(window_, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        DeleteObject(font_);
        DeleteObject(titleFont_);
        return exitCode_;
    }

private:
    [[nodiscard]] int scaled(int dips) const noexcept { return MulDiv(dips, static_cast<int>(dpi_), 96); }

    [[nodiscard]] std::wstring productTitle() const {
        return kind_ == Kind::Install ? widen(manifest->product.name) : widen(record->productName);
    }
    [[nodiscard]] std::wstring productVersion() const {
        return kind_ == Kind::Install ? widen(manifest->product.version) : widen(record->version);
    }

    static void registerClass() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = &Wizard::proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        // IDC_ARROW and IDI_APPLICATION, spelled for the wide functions (the headers' macros follow UNICODE).
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        wc.lpszClassName = kClassName;
        wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
        RegisterClassExW(&wc);
    }

    void makeFonts() {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof metrics;
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi_);
        font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        LOGFONTW title = metrics.lfMessageFont;
        title.lfHeight = MulDiv(title.lfHeight, 3, 2);
        title.lfWeight = FW_SEMIBOLD;
        titleFont_ = CreateFontIndirectW(&title);
    }

    HWND control(const wchar_t* type, const wchar_t* text, DWORD style, int id, HFONT font) {
        const HWND handle = CreateWindowExW(0, type, text, WS_CHILD | style, 0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                            GetModuleHandleW(nullptr), nullptr);
        SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return handle;
    }

    void createControls() {
        heading_ = control(L"STATIC", L"", WS_VISIBLE | SS_LEFT | SS_NOPREFIX, -1, titleFont_); // on every page
        body_ = control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, -1, font_);
        license_ = control(L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, -1, font_);
        accept_ = control(L"BUTTON", L"I accept the license agreement", BS_AUTOCHECKBOX | WS_TABSTOP, kIdAccept, font_);
        space_ = control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, -1, font_);
        progress_ = control(PROGRESS_CLASSW, L"", 0, -1, font_);
        SendMessageW(progress_, PBM_SETRANGE32, 0, 1000);
        status_ = control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, -1, font_);
        back_ = control(L"BUTTON", L"< Back", BS_PUSHBUTTON | WS_TABSTOP, kIdBack, font_);
        next_ = control(L"BUTTON", L"Next >", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, font_);
        cancel_ = control(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL, font_);
        if (kind_ == Kind::Install) {
            std::wstring text = widen(manifest->license);
            std::wstring crlf;
            crlf.reserve(text.size() + text.size() / 20);
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (text[i] == L'\n' && (i == 0 || text[i - 1] != L'\r')) {
                    crlf.push_back(L'\r');
                }
                crlf.push_back(text[i]);
            }
            SetWindowTextW(license_, crlf.c_str());
            for (std::size_t i = 0; i < manifest->components.size(); ++i) {
                const Component& component = manifest->components[i];
                if (component.required) {
                    continue;
                }
                const HWND box = control(L"BUTTON", widen(component.title).c_str(), BS_AUTOCHECKBOX | WS_TABSTOP,
                                         kIdComponent + static_cast<int>(i), font_);
                SendMessageW(box, BM_SETCHECK, selected[i] ? BST_CHECKED : BST_UNCHECKED, 0);
                const HWND note = control(L"STATIC", widen(component.description).c_str(), SS_LEFT | SS_NOPREFIX, -1, font_);
                components_.push_back({i, box, note});
            }
        }
        const int margin = scaled(20);
        const int width = scaled(560) - 2 * margin;
        MoveWindow(heading_, margin, scaled(18), width, scaled(30), FALSE);
        MoveWindow(body_, margin, scaled(56), width, scaled(250), FALSE);
        MoveWindow(license_, margin, scaled(84), width, scaled(210), FALSE);
        MoveWindow(accept_, margin, scaled(302), width, scaled(22), FALSE);
        // Up to eight choices (keel-pack's limit) fit between the heading and the space line; four or fewer
        // keep their descriptions.
        const int rowHeight = components_.empty() ? 62 : std::min(62, 228 / static_cast<int>(components_.size()));
        int y = scaled(72);
        for (const ComponentRow& row : components_) {
            MoveWindow(row.box, margin, y, width, scaled(22), FALSE);
            MoveWindow(row.note, margin + scaled(18), y + scaled(22), width - scaled(18), rowHeight >= 52 ? scaled(30) : 0, FALSE);
            y += scaled(rowHeight);
        }
        MoveWindow(space_, margin, scaled(310), width, scaled(22), FALSE);
        MoveWindow(progress_, margin, scaled(120), width, scaled(18), FALSE);
        MoveWindow(status_, margin, scaled(148), width, scaled(22), FALSE);
        const int buttonWidth = scaled(96);
        buttonTop_ = scaled(400) - scaled(46);
        closeLeft_ = scaled(560) - margin - buttonWidth;
        MoveWindow(cancel_, closeLeft_, buttonTop_, buttonWidth, scaled(28), FALSE);
        MoveWindow(next_, closeLeft_ - buttonWidth - scaled(10), buttonTop_, buttonWidth, scaled(28), FALSE);
        MoveWindow(back_, closeLeft_ - 2 * buttonWidth - scaled(18), buttonTop_, buttonWidth, scaled(28), FALSE);
    }

    [[nodiscard]] bool hasLicense() const { return kind_ == Kind::Install && !manifest->license.empty(); }
    [[nodiscard]] bool hasChoices() const { return kind_ == Kind::Install && !components_.empty(); }

    void show(HWND handle, bool visible) { ShowWindow(handle, visible ? SW_SHOW : SW_HIDE); }

    void showPage(Page page) {
        page_ = page;
        const bool install = kind_ == Kind::Install;
        show(body_, page == Page::Welcome || page == Page::Components || page == Page::Finish);
        show(license_, page == Page::License);
        show(accept_, page == Page::License);
        for (const ComponentRow& row : components_) {
            show(row.box, page == Page::Components);
            show(row.note, page == Page::Components);
        }
        show(space_, page == Page::Components);
        show(progress_, page == Page::Progress);
        show(status_, page == Page::Progress);
        show(back_, install && (page == Page::License || page == Page::Components));
        show(cancel_, page != Page::Finish);
        EnableWindow(cancel_, TRUE);
        EnableWindow(next_, TRUE);
        show(next_, page != Page::Progress);
        const std::wstring product = productTitle();
        switch (page) {
        case Page::Welcome:
            if (install) {
                SetWindowTextW(heading_, (L"Install " + product + L" " + productVersion()).c_str());
                std::wstring text = L"This installs " + product + L" " + productVersion() + L" by " + widen(manifest->product.vendor) +
                                    L" on this computer.\r\n\r\n";
                text += L"It installs into these folders:\r\n";
                bool vst3 = false;
                bool clap = false;
                for (const FileEntry& file : manifest->files) {
                    vst3 = vst3 || file.root == Root::Vst3;
                    clap = clap || file.root == Root::Clap;
                }
                if (vst3) {
                    text += L"    VST3 plug-in: " + environment_->vst3Root + L"\r\n";
                }
                if (clap) {
                    text += L"    CLAP plug-in: " + environment_->clapRoot + L"\r\n";
                }
                text += (manifest->application.empty() ? L"    Uninstaller: " : L"    Application: ") +
                        environment_->productDirectory(manifest->product) + L"\r\n\r\n";
                text += L"Close any program that has " + product + L" open, such as your DAW, before you continue.";
                SetWindowTextW(body_, text.c_str());
                SetWindowTextW(next_, !hasLicense() && !hasChoices() ? L"Install" : L"Next >");
            } else {
                SetWindowTextW(heading_, (L"Uninstall " + product + L" " + productVersion()).c_str());
                const std::wstring text = L"This removes " + product + L" from this computer: its plug-ins, the application and their files.\r\n\r\n" +
                                          L"Presets you saved and your settings stay where they are.\r\n\r\nClose any program that has " +
                                          product + L" open, such as your DAW, before you continue.";
                SetWindowTextW(body_, text.c_str());
                SetWindowTextW(next_, L"Uninstall");
            }
            SetFocus(next_);
            break;
        case Page::License:
            SetWindowTextW(heading_, L"License agreement");
            SetWindowTextW(next_, hasChoices() ? L"Next >" : L"Install");
            EnableWindow(next_, SendMessageW(accept_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            SetFocus(license_);
            break;
        case Page::Components:
            SetWindowTextW(heading_, L"Choose what to install");
            SetWindowTextW(body_, L"");
            SetWindowTextW(next_, L"Install");
            refreshSpace();
            SetFocus(components_.front().box);
            break;
        case Page::Progress:
            SetWindowTextW(heading_, ((install ? L"Installing " : L"Removing ") + product).c_str());
            SendMessageW(progress_, PBM_SETPOS, 0, 0);
            break;
        case Page::Finish:
            SetWindowTextW(next_, L"Close");
            // Cancel is gone: Close takes its place at the right.
            SetWindowPos(next_, nullptr, closeLeft_, buttonTop_, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            SetFocus(next_);
            break;
        }
    }

    void refreshSpace() {
        bool any = false;
        for (const ComponentRow& row : components_) {
            selected[row.index] = SendMessageW(row.box, BM_GETCHECK, 0, 0) == BST_CHECKED;
            any = any || selected[row.index];
        }
        const std::uint64_t bytes = requiredBytes(*manifest, selected);
        SetWindowTextW(space_, (L"Space required: " + std::to_wstring((bytes + (1u << 20) - 1) >> 20) + L" MB").c_str());
        EnableWindow(next_, any);
    }

    void advance() {
        switch (page_) {
        case Page::Welcome:
            if (hasLicense()) {
                showPage(Page::License);
            } else if (hasChoices()) {
                showPage(Page::Components);
            } else {
                start();
            }
            break;
        case Page::License:
            if (hasChoices()) {
                showPage(Page::Components);
            } else {
                start();
            }
            break;
        case Page::Components:
            start();
            break;
        case Page::Progress:
            break;
        case Page::Finish:
            DestroyWindow(window_);
            break;
        }
    }

    void retreat() {
        if (page_ == Page::Components) {
            showPage(hasLicense() ? Page::License : Page::Welcome);
        } else if (page_ == Page::License) {
            showPage(Page::Welcome);
        }
    }

    void start() {
        showPage(Page::Progress);
        observer_ = std::make_unique<WindowObserver>(window_);
        const HWND window = window_;
        WindowObserver* observer = observer_.get();
        if (kind_ == Kind::Install) {
            worker_ = std::thread([this, window, observer] {
                auto* result = new EngineResult(install(*environment_, *manifest, payload, selected, allowDowngrade, *observer, *log_));
                PostMessageW(window, kDoneMessage, 0, reinterpret_cast<LPARAM>(result));
            });
        } else {
            worker_ = std::thread([this, window, observer] {
                auto* result = new EngineResult(uninstall(*environment_, productDirectory, *observer, *log_));
                PostMessageW(window, kDoneMessage, 0, reinterpret_cast<LPARAM>(result));
            });
        }
    }

    void finish(const EngineResult& result) {
        exitCode_ = exitCodeOf(result);
        const std::wstring product = productTitle();
        const bool install = kind_ == Kind::Install;
        std::wstring text;
        if (result.outcome.ok) {
            SetWindowTextW(heading_, (install ? product + L" is installed" : product + L" is removed").c_str());
            text = install ? L"Your DAW lists the plug-ins after it scans its plug-in folders again." : L"Your presets and settings were kept.";
            if (result.restartRequired) {
                text += L"\r\n\r\nA program was using some files. Restart the computer to finish.";
            }
        } else {
            SetWindowTextW(heading_, result.cancelled ? L"Cancelled" : (install ? L"The installation did not finish" : L"Uninstalling did not finish"));
            text = result.outcome.message;
            if (install && !result.newerInstalled) {
                text += L"\r\n\r\nNothing was changed on this computer.";
            }
            if (!log_->path().empty()) {
                text += L"\r\n\r\nThe details are in " + log_->path();
            }
        }
        SetWindowTextW(body_, text.c_str());
        showPage(Page::Finish);
    }

    bool confirmCancel() {
        if (page_ != Page::Progress) {
            exitCode_ = kExitCancelled;
            return true;
        }
        const std::wstring question = kind_ == Kind::Install ? L"Stop installing? What was installed so far is removed again." : L"Stop uninstalling? Some files will remain.";
        if (MessageBoxW(window_, question.c_str(), L"Setup", MB_YESNO | MB_ICONQUESTION) == IDYES) {
            observer_->cancel.store(true, std::memory_order_relaxed);
            EnableWindow(cancel_, FALSE);
        }
        return false;
    }

    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == IDOK) {
                advance();
            } else if (id == kIdBack) {
                retreat();
            } else if (id == IDCANCEL) {
                if (page_ == Page::Finish) {
                    DestroyWindow(window_);
                } else if (confirmCancel()) {
                    DestroyWindow(window_);
                }
            } else if (id == kIdAccept && HIWORD(wParam) == BN_CLICKED) {
                EnableWindow(next_, SendMessageW(accept_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            } else if (id >= kIdComponent && HIWORD(wParam) == BN_CLICKED) {
                refreshSpace();
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            const HDC dc = reinterpret_cast<HDC>(wParam);
            SetBkMode(dc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        case kStatusMessage: {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lParam));
            SetWindowTextW(status_, text->c_str());
            return 0;
        }
        case kProgressMessage:
            SendMessageW(progress_, PBM_SETPOS, wParam, 0);
            return 0;
        case kInUseMessage: {
            auto* question = reinterpret_cast<InUseQuestion*>(lParam);
            const std::wstring text = question->path + L"\r\n\r\nA program is using this file, probably a DAW with " + productTitle() +
                                      L" loaded. Close that program and choose Try Again.\r\n\r\nContinue finishes this file after a restart. " +
                                      L"Cancel stops" + (kind_ == Kind::Install ? L" and undoes the installation." : L".");
            const int answer = MessageBoxW(window_, text.c_str(), L"A file is in use", MB_CANCELTRYCONTINUE | MB_ICONWARNING);
            question->answer = answer == IDTRYAGAIN ? InUse::Retry : answer == IDCONTINUE ? InUse::Defer : InUse::Cancel;
            return 0;
        }
        case kDoneMessage: {
            std::unique_ptr<EngineResult> result(reinterpret_cast<EngineResult*>(lParam));
            if (worker_.joinable()) {
                worker_.join();
            }
            finish(*result);
            return 0;
        }
        case WM_CLOSE:
            if (page_ == Page::Finish || confirmCancel()) {
                DestroyWindow(window_);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window_, message, wParam, lParam);
        }
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            auto* self = static_cast<Wizard*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->window_ = hwnd;
        }
        auto* self = reinterpret_cast<Wizard*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self != nullptr ? self->handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
    }

    struct ComponentRow {
        std::size_t index;
        HWND box;
        HWND note;
    };

    Kind kind_;
    const Environment* environment_;
    Log* log_;
    UINT dpi_ = 96;
    HFONT font_ = nullptr;
    HFONT titleFont_ = nullptr;
    HWND window_ = nullptr;
    HWND heading_ = nullptr;
    HWND body_ = nullptr;
    HWND license_ = nullptr;
    HWND accept_ = nullptr;
    HWND space_ = nullptr;
    HWND progress_ = nullptr;
    HWND status_ = nullptr;
    HWND back_ = nullptr;
    HWND next_ = nullptr;
    HWND cancel_ = nullptr;
    int closeLeft_ = 0; ///< the rightmost button's place
    int buttonTop_ = 0;
    std::vector<ComponentRow> components_;
    Page page_ = Page::Welcome;
    std::unique_ptr<WindowObserver> observer_;
    std::thread worker_;
    int exitCode_ = kExitCancelled;
};

} // namespace

int exitCodeOf(const EngineResult& result) noexcept {
    if (result.newerInstalled) {
        return kExitNewerInstalled;
    }
    if (result.cancelled) {
        return kExitCancelled;
    }
    if (!result.outcome.ok) {
        return kExitFailure;
    }
    return result.restartRequired ? kExitRestartRequired : kExitSuccess;
}

void showError(std::wstring_view message) {
    MessageBoxW(nullptr, std::wstring(message).c_str(), L"Setup", MB_OK | MB_ICONERROR);
}

int runInstallWizard(const Manifest& manifest, std::span<const std::uint8_t> payload, const Environment& environment, std::vector<bool> selected,
                     bool allowDowngrade, Log& log) {
    Wizard wizard(Wizard::Kind::Install, environment, log);
    wizard.manifest = &manifest;
    wizard.payload = payload;
    wizard.selected = std::move(selected);
    wizard.allowDowngrade = allowDowngrade;
    return wizard.run();
}

int runUninstallWizard(const InstallRecord& record, const std::wstring& productDirectory, const Environment& environment, Log& log) {
    Wizard wizard(Wizard::Kind::Uninstall, environment, log);
    wizard.record = &record;
    wizard.productDirectory = productDirectory;
    return wizard.run();
}

} // namespace keel::installer
