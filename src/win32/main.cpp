// WTL application and message loop setup follows acesms (see docs/REUSE.md).
#include "machine.h"
#include "app_icon.h"
#include "audio_output.h"
#include "bios_settings.h"
#include "cheat_dialog.h"
#include "presenter.h"
#include "media_identity.h"
#include "pad_profile.h"
#include "replay.h"
#include "save_ram.h"
#include "state_title.h"
#include "storage.h"

#include <atlbase.h>
#include <atlapp.h>

WTL::CAppModule _Module;

#include <atlwin.h>
#include <atluser.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace acemd::win32 {
namespace {

constexpr UINT_PTR slotNoticeTimer = 2;
constexpr UINT_PTR shortcutTimer = 3;
constexpr UINT driveMessage = WM_APP + 1;
constexpr UINT slotNoticeMilliseconds = 2000;
constexpr unsigned refreshHz = 60;
constexpr std::int64_t nanosPerSecond = 1'000'000'000;
constexpr unsigned maxWindowScale = 5;
constexpr UINT fileStateMenuPosition = 3;
constexpr std::string_view windowScaleKey = "window-scale";
constexpr std::string_view pixelAspectKey = "pixel-aspect";
constexpr std::string_view analogProfileKey = "analog-audio-profile";
constexpr DWORD windowedStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
constexpr LPARAM altPressed = 1L << 29;
constexpr LPARAM keyRepeated = 1L << 30;
constexpr wchar_t aboutTitle[] = ACEMD_PRODUCT_NAME L" \u306B\u3064\u3044\u3066";
enum Command { openGame = 100, pauseRom, resetRom, exitApp, editButtons, saveState, loadState,
    manageStates, firstStateSlot, fastForwardCommand = firstStateSlot + Storage::stateSlotCount,
    settingsCommand, aboutCommand, fullscreenCommand, pixelAspect, screenAspect, gameInfo,
    searchMemoryCommand, editCheatsCommand, closeGameCommand };

struct PadProfileDialog {
    const std::wstring& mediaName;
    PadKinds kinds;
    bool editing{};
};

INT_PTR CALLBACK padProfileDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    constexpr std::array fields{IDC_PAD_PROFILE_1, IDC_PAD_PROFILE_2};
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        const auto& settings = *reinterpret_cast<const PadProfileDialog*>(lparam);
        if (settings.editing)
            SetDlgItemTextW(dialog, IDC_PAD_PROFILE_HINT, L"Changes apply on the next reset.");
        SetDlgItemTextW(dialog, IDC_PAD_PROFILE_MEDIA, settings.mediaName.c_str());
        for (std::size_t port = 0; port < fields.size(); ++port) {
            SendDlgItemMessageW(dialog, fields[port], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"3-button"));
            SendDlgItemMessageW(dialog, fields[port], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"6-button"));
            SendDlgItemMessageW(dialog, fields[port], CB_SETCURSEL, settings.kinds[port] == PadKind::six, 0);
        }
        return TRUE;
    }
    if (message == WM_COMMAND && (LOWORD(wparam) == IDOK || LOWORD(wparam) == IDCANCEL)) {
        if (LOWORD(wparam) == IDOK) {
            auto& settings = *reinterpret_cast<PadProfileDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
            for (std::size_t port = 0; port < fields.size(); ++port)
                settings.kinds[port] = SendDlgItemMessageW(dialog, fields[port], CB_GETCURSEL, 0, 0) == 1
                    ? PadKind::six : PadKind::three;
        }
        EndDialog(dialog, LOWORD(wparam));
        return TRUE;
    }
    return FALSE;
}

void applyPadKinds(Machine& machine, const PadKinds& kinds)
{
    for (unsigned port = 0; port < kinds.size(); ++port)
        machine.setPadKind(port, kinds[port]);
}

std::wstring displayZipEntryName(std::string_view name)
{
    const int size = static_cast<int>(name.size());
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int length = MultiByteToWideChar(codePage, flags, name.data(), size, nullptr, 0);
    if (length == 0) {
        // ZIP's legacy filename encoding is IBM code page 437.
        codePage = 437;
        flags = 0;
        length = MultiByteToWideChar(codePage, flags, name.data(), size, nullptr, 0);
    }
    if (length == 0)
        return L"(Unknown)";
    std::wstring display(length, L'\0');
    MultiByteToWideChar(codePage, flags, name.data(), size, display.data(), length);
    std::ranges::replace_if(display, [](wchar_t ch) { return ch < L' '; }, L'\uFFFD');
    return display;
}

std::wstring describeHeader(const auto& read, std::wstring* gameTitle = nullptr, bool preferDomestic = false)
{
    const auto field = [&](unsigned offset, unsigned length) {
        std::wstring value;
        for (unsigned i = 0; i < length; ++i) {
            const auto byte = read(offset + i);
            value += byte >= 0x20 && byte <= 0x7e ? static_cast<wchar_t>(byte) : L' ';
        }
        const auto first = value.find_first_not_of(L' ');
        return first == std::wstring::npos ? std::wstring{} : value.substr(first, value.find_last_not_of(L' ') - first + 1);
    };
    const auto titleField = [&](unsigned offset) {
        constexpr UINT shiftJis = 932;
        std::array<char, 48> bytes;
        for (unsigned i = 0; i < bytes.size(); ++i) {
            const auto byte = read(offset + i);
            bytes[i] = byte < 0x20 || byte == 0x7f || byte == 0xff ? ' ' : static_cast<char>(byte);
        }
        std::array<wchar_t, bytes.size()> decoded;
        const auto length = MultiByteToWideChar(shiftJis, MB_ERR_INVALID_CHARS, bytes.data(),
            static_cast<int>(bytes.size()), decoded.data(), static_cast<int>(decoded.size()));
        const std::wstring_view text(decoded.data(), length);
        const auto first = text.find_first_not_of(L" \u3000");
        return first == std::wstring_view::npos ? std::wstring{}
            : std::wstring(text.substr(first, text.find_last_not_of(L" \u3000") - first + 1));
    };
    const auto domestic = titleField(0x120);
    const auto overseas = titleField(0x150);
    if (gameTitle) {
        const auto& preferred = preferDomestic ? domestic : overseas;
        const auto& alternate = preferDomestic ? overseas : domestic;
        *gameTitle = preferred.empty() ? alternate : preferred;
    }
    const auto unknown = [](const std::wstring& value) { return value.empty() ? std::wstring(L"(Unknown)") : value; };
    const auto serial = field(0x180, 14);
    const auto separator = serial.rfind(L'-');
    auto revision = separator != std::wstring::npos ? serial.substr(separator + 1) : std::wstring{};
    if (revision.find_first_not_of(L"0123456789.") != std::wstring::npos)
        revision.clear();
    std::array<std::uint8_t, regionFieldSize> regionBytes;
    for (unsigned i = 0; i < regionBytes.size(); ++i)
        regionBytes[i] = read(regionFieldOffset + i);
    const auto mask = regionMask(regionBytes);
    std::wstring regions;
    constexpr std::array regionOrder{Region::japan, Region::japanPal, Region::northAmerica, Region::europe};
    for (unsigned i = 0; i < regionOrder.size(); ++i) {
        if (mask & (1u << i)) {
            if (!regions.empty())
                regions += L", ";
            regions += regionName(regionOrder[i]);
        }
    }
    return L"Domestic title: " + unknown(domestic) + L"\nOverseas title: " + unknown(overseas)
        + L"\nProduct number: " + unknown(revision.empty() ? serial : serial.substr(0, separator))
        + L"\nVersion / revision: " + unknown(revision) + L"\nHeader regions: " + unknown(regions);
}

INT_PTR CALLBACK editTitleDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_INITDIALOG) {
        const auto* title = reinterpret_cast<const std::wstring*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        SetDlgItemTextW(dialog, IDC_STATE_TITLE, title->c_str());
        return TRUE;
    }
    if (message == WM_COMMAND && (LOWORD(wparam) == IDOK || LOWORD(wparam) == IDCANCEL)) {
        if (LOWORD(wparam) == IDOK) {
            auto& title = *reinterpret_cast<std::wstring*>(GetWindowLongPtrW(dialog, DWLP_USER));
            const auto edit = GetDlgItem(dialog, IDC_STATE_TITLE);
            title.resize(GetWindowTextLengthW(edit) + 1);
            title.resize(GetWindowTextW(edit, title.data(), static_cast<int>(title.size())));
        }
        EndDialog(dialog, LOWORD(wparam));
        return TRUE;
    }
    return FALSE;
}

std::filesystem::path databasePath()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0)
            throw std::runtime_error("Could not find the acemd executable path");
        if (length < path.size()) {
            path.resize(length);
            return std::filesystem::path(path).parent_path() / "acemd.sqlite3";
        }
        path.resize(path.size() * 2);
    }
}

class Window final : public ATL::CWindowImpl<Window> {
public:
    DECLARE_WND_CLASS_EX(L"acemdDiagnosticWindow", CS_HREDRAW | CS_VREDRAW, -1)

    Window(bool smoke, bool inputSmoke, bool audioSmoke, bool sramSmoke, bool biosSmoke, bool cdAudioSmoke,
        std::optional<std::uint64_t> expected, const std::filesystem::path& database)
        : smoke_(smoke), inputSmoke_(inputSmoke), audioSmoke_(audioSmoke), sramSmoke_(sramSmoke), expected_(expected),
          biosSmoke_(biosSmoke), cdAudioSmoke_(cdAudioSmoke), exitCode_(smoke ? 1 : 0)
    {
        if (!smoke_) {
            storage_.emplace(database.empty() ? databasePath() : database);
            biosRegistrations_ = storage_->biosRegistrations();
            if (const auto scale = storage_->read(Storage::Kind::settings, windowScaleKey);
                scale && scale->size() == 1 && scale->front() >= 1 && scale->front() <= maxWindowScale)
                windowScale_ = scale->front();
            if (const auto saved = storage_->read(Storage::Kind::settings, Storage::inputBindingsKey)) {
                if (const auto bindings = decodeInputBindings(*saved))
                    inputBindings_ = *bindings;
            }
            if (const auto saved = storage_->padKinds({}))
                defaultPadKinds_ = *saved;
            if (const auto saved = storage_->read(Storage::Kind::settings, pixelAspectKey))
                squarePixels_ = saved->size() == 1 && saved->front() == 1;
            if (const auto saved = storage_->read(Storage::Kind::settings, analogProfileKey))
                analogSettings_ = decodeAnalogSettings(std::string(saved->begin(), saved->end()));
        }
        configuredPadKinds_ = defaultPadKinds_;
    }
    ~Window()
    {
        if (m_hWnd)
            DestroyWindow();
        if (fullscreen_ && menu_)
            DestroyMenu(menu_);
    }

    void show(int showCommand, const std::filesystem::path& initialRom, bool bios,
        const std::optional<std::filesystem::path>& cue)
    {
        RECT workArea{};
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0))
            throw std::runtime_error("Could not read the desktop work area");
        RECT bounds{workArea.left, workArea.top,
            workArea.left + static_cast<LONG>(displayWidth), workArea.top + static_cast<LONG>(displayHeight)};
        if (!Create(nullptr, bounds, L"acemd", windowedStyle))
            throw std::runtime_error("Could not create the WTL window");
        if (!smoke_)
            ::DragAcceptFiles(m_hWnd, TRUE);
        updateWindowIcons(GetDpiForWindow(m_hWnd));

        createMenus();
        updateStateMenu();
        sizeWindow(workArea.left, workArea.top);

        presenter_.emplace(m_hWnd);
        updateFrame();
        ShowWindow(showCommand == SW_SHOWMAXIMIZED ? SW_SHOWNORMAL : showCommand);
        if (!::DrawMenuBar(m_hWnd))
            throw std::runtime_error("Could not draw the menu bar");
        if (!initialRom.empty()) {
            if (smoke_ || bios)
                load({initialRom, bios, cue});
            else
                openImage(initialRom);
        }
        if (inputSmoke_) {
            SendMessage(WM_KEYDOWN, 'Z', 0);
            SendMessage(WM_KEYDOWN, 'Q', 0);
        }
        if (smoke_)
            start();
        else if (!SetTimer(shortcutTimer, 1000 / refreshHz))
            throw std::runtime_error("Could not start the XInput shortcut timer");
        UpdateWindow();
    }

    bool stepWhenIdle()
    {
        if (!running_)
            return false;
        if (fastForward_) {
            SendMessage(driveMessage);
        } else {
            const auto timer = driveTimer_.get();
            const auto ready = MsgWaitForMultipleObjectsEx(1, &timer, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (ready == WAIT_OBJECT_0)
                SendMessage(driveMessage);
            else if (ready != WAIT_OBJECT_0 + 1)
                throw std::runtime_error("Could not wait for the frame timer");
        }
        return running_;
    }

    BOOL ProcessWindowMessage(HWND, UINT message, WPARAM wparam, LPARAM keyFlags, LRESULT& result,
        DWORD map = 0) override
    {
        if (map != 0)
            return FALSE;

        result = 0;
        try {
            switch (message) {
            case WM_SETCURSOR:
                if (fullscreen_ && reinterpret_cast<HWND>(wparam) == m_hWnd && LOWORD(keyFlags) == HTCLIENT) {
                    ::SetCursor(fullscreenMenuOpen_ ? ::LoadCursor(nullptr, IDC_ARROW) : nullptr);
                    result = TRUE;
                    return TRUE;
                }
                return FALSE;
            case WM_CONTEXTMENU:
                if (!fullscreen_)
                    return FALSE;
                showFullscreenMenu({GET_X_LPARAM(keyFlags), GET_Y_LPARAM(keyFlags)});
                return TRUE;
            case WM_DROPFILES:
                openDroppedImage(reinterpret_cast<HDROP>(wparam));
                return TRUE;
            case WM_COMMAND:
                if (LOWORD(wparam) >= firstStateSlot && LOWORD(wparam) < firstStateSlot + Storage::stateSlotCount) {
                    selectStateSlot(LOWORD(wparam) - firstStateSlot + 1);
                    return TRUE;
                }
                switch (LOWORD(wparam)) {
                case openGame: chooseImage(); break;
                case closeGameCommand: closeGame(); break;
                case saveState: case loadState: quickState(LOWORD(wparam) == saveState); break;
                case manageStates:
                    if (storage_ && machine_ && DialogBoxParamW(_Module.GetResourceInstance(), MAKEINTRESOURCEW(IDD_STATE_MANAGER),
                        m_hWnd, stateManagerDialog, reinterpret_cast<LPARAM>(this)) == -1)
                        throw std::runtime_error("Could not open the state manager");
                    break;
                case fastForwardCommand: toggleFastForward(); break;
                case searchMemoryCommand: case editCheatsCommand: openCheats(LOWORD(wparam) == editCheatsCommand); break;
                case fullscreenCommand: toggleFullscreen(); break;
                case pixelAspect: case screenAspect: setPixelAspect(LOWORD(wparam) == pixelAspect); break;
                case gameInfo:
                    if (machine_)
                        ::MessageBoxW(m_hWnd, gameInfo_.c_str(), L"Game info", MB_OK | MB_ICONINFORMATION);
                    break;
                case aboutCommand:
                    ::MessageBoxW(m_hWnd, ACEMD_PRODUCT_NAME L"\nVersion " ACEMD_PRODUCT_VERSION
                        L"\n\nCopyright \u00A9 2026 ACoward", aboutTitle, MB_OK | MB_ICONINFORMATION);
                    break;
                case settingsCommand: {
                    const auto previousSlot = inputBindings_.pads.front().slot;
                    auto audio = analogSettings_;
                    if (storage_ && showSettings(m_hWnd, _Module.GetResourceInstance(), biosRegistrations_, inputBindings_, audio)) {
                        frontendSettingsDirty_ = true;
                        keyboard_.reset();
                        if (inputBindings_.pads.front().slot != previousSlot)
                            inputShortcuts_ = {};
                        if (audio != analogSettings_) {
                            analogSettings_ = audio;
                            if (machine_)
                                machine_->setAnalogSettings(audio);
                        }
                    }
                    break;
                }
                case pauseRom:
                    if (running_) {
                        pause();
                        updateFrame();
                    } else {
                        start();
                    }
                    break;
                case resetRom: {
                    if (machine_) {
                        const auto resume = running_;
                        pause();
                        applyPadKinds(*machine_, configuredPadKinds_);
                        machine_->reset();
                        clearSlotNotice();
                        if (resume)
                            start();
                        else
                            updateFrame();
                    }
                    break;
                }
                case editButtons: editPadKinds(); break;
                case exitApp: PostMessage(WM_CLOSE); break;
                default: return FALSE;
                }
                return TRUE;
            case WM_KEYDOWN:
            case WM_KEYUP: {
                if (wparam == VK_F9) {
                    if (message == WM_KEYDOWN && !(keyFlags & keyRepeated))
                        openCheats(false);
                    return TRUE;
                }
                if (wparam == VK_F2 || wparam == VK_F7) {
                    if (message == WM_KEYDOWN && !(keyFlags & keyRepeated)) {
                        if (wparam == VK_F2) {
                            toggleFastForward();
                        } else {
                            fpsVisible_ = !fpsVisible_;
                            updateFps(true);
                            Invalidate(FALSE);
                        }
                    }
                    return TRUE;
                }
                if (wparam >= '0' && wparam <= '9') {
                    const auto digit = wparam - '0';
                    if (message == WM_KEYDOWN && !(keyFlags & keyRepeated))
                        selectStateSlot(static_cast<unsigned>(digit ? digit : Storage::stateSlotCount));
                    return TRUE;
                }
                if (wparam == VK_F8) {
                    if (message == WM_KEYDOWN && !(keyFlags & keyRepeated) && !fullscreen_)
                        cycleWindowScale();
                    return TRUE;
                }
                if (wparam == VK_F5 || wparam == VK_F6) {
                    if (message == WM_KEYDOWN && !(keyFlags & keyRepeated))
                        quickState(wparam == VK_F5);
                    return TRUE;
                }
                const auto key = keyboardKey(wparam, keyFlags);
                if (!key || key >= keyboard_.size() || !std::ranges::any_of(inputBindings_.pads, [&](const auto& pad) {
                        return std::ranges::find(pad.keys, key) != pad.keys.end();
                    }))
                    return FALSE;
                if (key != VK_PAUSE || message == WM_KEYDOWN)
                    keyboard_.set(key, message == WM_KEYDOWN);
                return TRUE;
            }
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP:
                if (wparam == VK_F9 && (keyFlags & altPressed)) {
                    if (message == WM_SYSKEYDOWN && !(keyFlags & keyRepeated))
                        openCheats(true);
                    return TRUE;
                }
                if (wparam != VK_RETURN || !(keyFlags & altPressed))
                    return FALSE;
                if (message == WM_SYSKEYDOWN && !(keyFlags & keyRepeated))
                    toggleFullscreen();
                return TRUE;
            case WM_SYSCHAR:
                return wparam == L'\r';
            case WM_DPICHANGED: {
                const auto& suggested = *reinterpret_cast<const RECT*>(keyFlags);
                updateWindowIcons(HIWORD(wparam));
                if (fullscreen_)
                    sizeFullscreen();
                else
                    sizeWindow(suggested.left, suggested.top, HIWORD(wparam));
                return TRUE;
            }
            case WM_DISPLAYCHANGE:
                if (fullscreen_)
                    sizeFullscreen();
                return FALSE;
            case WM_ACTIVATE:
                shortcutsActive_ = LOWORD(wparam) != WA_INACTIVE && !HIWORD(wparam);
                if (!shortcutsActive_)
                    inputShortcuts_.suspend();
                return FALSE;
            case WM_KILLFOCUS:
                keyboard_.reset();
                return FALSE;
            case driveMessage:
                if (running_) {
                    tick();
                    if (running_ && !fastForward_)
                        armFrameTimer();
                }
                return TRUE;
            case WM_TIMER:
                if (wparam == slotNoticeTimer) {
                    clearSlotNotice();
                    Invalidate(FALSE);
                    return TRUE;
                }
                if (wparam == shortcutTimer) {
                    if (!running_)
                        pollPlayerOne();
                    return TRUE;
                }
                return FALSE;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                BeginPaint(&paint);
                EndPaint(&paint);
                if (presenter_ && !IsIconic())
                    presenter_->present(machine_ ? machine_->presentationFrame() : idleFrame_,
                        false, slotNotice_, fpsText_, running_ && fastForward_, squarePixels_);
                return TRUE;
            }
            case WM_ERASEBKGND:
                result = 1;
                return TRUE;
            case WM_CLOSE:
                if (!saveGame() || !saveSettings()) {
                    if (!smoke_)
                        return TRUE;
                    exitCode_ = 1;
                }
                return FALSE;
            case WM_DESTROY:
                pause();
                PostQuitMessage(exitCode_);
                return TRUE;
            default:
                return FALSE;
            }
        } catch (const std::exception& error) {
            exitCode_ = 1;
            if (smoke_)
                std::fprintf(stderr, "%s\n", error.what());
            else
                MessageBoxA(m_hWnd, error.what(), "acemd diagnostic error", MB_OK | MB_ICONERROR);
            PostMessage(WM_CLOSE);
            return TRUE;
        }
    }

private:
    void createMenus()
    {
        WTL::CMenu bar(::CreateMenu());
        const auto append = [](HMENU menu, UINT_PTR id, const wchar_t* label, UINT flags = MF_STRING) {
            if (!AppendMenuW(menu, flags, id, label))
                throw std::runtime_error("Could not populate the menu");
        };
        const auto submenu = [&](HMENU parent, const wchar_t* label) {
            WTL::CMenu child(::CreatePopupMenu());
            if (!child.m_hMenu)
                throw std::runtime_error("Could not create a submenu");
            append(parent, reinterpret_cast<UINT_PTR>(child.m_hMenu), label, MF_POPUP);
            return child.Detach();
        };
        fileMenu_ = submenu(bar, L"&File");
        append(fileMenu_, openGame, L"&Open...");
        append(fileMenu_, closeGameCommand, L"&Close Game");
        append(fileMenu_, editButtons, L"Edit &Button Setting");
        stateMenu_ = submenu(fileMenu_, L"&State");
        append(stateMenu_, manageStates, L"&Manage State");
        append(stateMenu_, loadState, L"&Load\tF6");
        append(stateMenu_, saveState, L"&Save\tF5");
        append(stateMenu_, 0, nullptr, MF_SEPARATOR);
        for (unsigned slot = 0; slot < Storage::stateSlotCount; ++slot)
            append(stateMenu_, firstStateSlot + slot, L"");
        append(fileMenu_, settingsCommand, L"S&etting...");
        append(fileMenu_, exitApp, L"E&xit");

        emulationMenu_ = submenu(bar, L"&Emulation");
        append(emulationMenu_, pauseRom, L"&Pause");
        append(emulationMenu_, resetRom, L"&Reset");
        append(emulationMenu_, fastForwardCommand, L"Fast &forward\tF2");
        append(emulationMenu_, fullscreenCommand, L"Full&screen\tAlt+Enter");
        append(emulationMenu_, 0, nullptr, MF_SEPARATOR);
        append(emulationMenu_, searchMemoryCommand, L"&Memory Search...\tF9");
        append(emulationMenu_, editCheatsCommand, L"&Cheat Editor...\tAlt+F9");

        viewMenu_ = submenu(bar, L"&View");
        append(viewMenu_, pixelAspect, L"&Pixel Aspect 1:1");
        append(viewMenu_, screenAspect, L"&Screen Aspect 4:3");

        helpMenu_ = submenu(bar, L"&Help");
        append(helpMenu_, aboutCommand, L"&About");
        append(helpMenu_, gameInfo, L"&Game info");
        if (!SetMenu(bar))
            throw std::runtime_error("Could not set the menu");
        menu_ = bar.Detach();
    }

    std::wstring stateSlotDetails(unsigned slot) const
    {
        const auto& info = stateSlots_[slot - 1];
        if (!info)
            return L"(Empty)";
        auto label = info->savedAt.empty() ? L"(unknown date)"
            : std::wstring(info->savedAt.begin(), info->savedAt.end());
        if (!info->title.empty()) {
            label += L" ";
            label.append(info->title.begin(), info->title.end());
        }
        return label;
    }

    void updateStateMenu()
    {
        for (unsigned slot = 1; slot <= Storage::stateSlotCount; ++slot) {
            auto text = L"Slot " + std::to_wstring(slot) + L"  ";
            for (const auto c : stateSlotDetails(slot)) {
                if (c == L'&')
                    text += L'&';
                text += c;
            }
            MENUITEMINFOW item{sizeof(MENUITEMINFOW)};
            item.fMask = MIIM_STRING | MIIM_STATE;
            item.fState = slot == stateSlot_ ? MFS_CHECKED : MFS_UNCHECKED;
            item.dwTypeData = text.data();
            if (!SetMenuItemInfoW(stateMenu_, firstStateSlot + slot - 1, FALSE, &item))
                throw std::runtime_error("Could not update the state slot menu");
        }
    }

    void clearSlotNotice()
    {
        KillTimer(slotNoticeTimer);
        slotNotice_.clear();
    }

    void showSlotNotice(std::wstring text)
    {
        slotNotice_ = std::move(text);
        if (!SetTimer(slotNoticeTimer, slotNoticeMilliseconds))
            throw std::runtime_error("Could not start the state slot notification timer");
        Invalidate(FALSE);
    }

    void selectStateSlot(unsigned slot)
    {
        if (stateSlot_ == slot)
            return;
        stateSlot_ = slot;
        updateStateMenu();
        if (storage_ && machine_)
            showSlotNotice(L"Slot " + std::to_wstring(slot) + L" \u2014 " + stateSlotDetails(slot));
    }

    void refreshStateSlots()
    {
        stateSlots_ = storage_->stateSlots(stateKey_);
        updateStateMenu();
    }

    void editTitle(HWND owner, unsigned slot)
    {
        const auto& info = stateSlots_[slot - 1];
        if (!info)
            return;
        std::wstring title(info->title.begin(), info->title.end());
        const auto result = DialogBoxParamW(_Module.GetResourceInstance(), MAKEINTRESOURCEW(IDD_STATE_TITLE),
            owner, editTitleDialog, reinterpret_cast<LPARAM>(&title));
        if (result == -1)
            throw std::runtime_error("Could not open the state title dialog");
        if (result == IDOK) {
            storage_->renameState(stateKey_, slot, std::u16string(title.begin(), title.end()));
            refreshStateSlots();
            Invalidate(FALSE);
        }
    }

    static INT_PTR CALLBACK stateManagerDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
    {
        try {
            if (message != WM_INITDIALOG && message != WM_COMMAND)
                return FALSE;
            if (message == WM_INITDIALOG)
                ::SetWindowLongPtrW(dialog, DWLP_USER, lparam);
            const auto self = reinterpret_cast<Window*>(::GetWindowLongPtrW(dialog, DWLP_USER));
            const auto list = ::GetDlgItem(dialog, IDC_STATE_LIST);
            auto selected = ::SendMessageW(list, LB_GETCURSEL, 0, 0);
            if (message == WM_COMMAND) {
                switch (LOWORD(wparam)) {
                case IDCANCEL:
                    EndDialog(dialog, IDCANCEL);
                    return TRUE;
                case IDC_STATE_LIST:
                    if (HIWORD(wparam) == LBN_SELCHANGE)
                        break;
                    if (HIWORD(wparam) != LBN_DBLCLK)
                        return FALSE;
                    [[fallthrough]];
                case IDC_EDIT_STATE_TITLE:
                    if (selected != LB_ERR)
                        self->editTitle(dialog, static_cast<unsigned>(selected) + 1);
                    break;
                default:
                    return FALSE;
                }
            } else {
                selected = self->stateSlot_ - 1;
            }
            if (message == WM_INITDIALOG || LOWORD(wparam) != IDC_STATE_LIST || HIWORD(wparam) == LBN_DBLCLK) {
                ::SendMessageW(list, LB_RESETCONTENT, 0, 0);
                for (unsigned slot = 1; slot <= Storage::stateSlotCount; ++slot) {
                    const auto row = L"Slot " + std::to_wstring(slot) + L"  " + self->stateSlotDetails(slot);
                    if (::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str())) < 0)
                        throw std::runtime_error("Could not list the state slots");
                }
                ::SendMessageW(list, LB_SETCURSEL, selected, 0);
            }
            ::EnableWindow(::GetDlgItem(dialog, IDC_EDIT_STATE_TITLE), selected != LB_ERR && self->stateSlots_[selected].has_value());
            return TRUE;
        } catch (const std::exception& error) {
            MessageBoxA(dialog, error.what(), "Manage State", MB_OK | MB_ICONERROR);
            return TRUE;
        }
    }

    void setPixelAspect(bool squarePixels)
    {
        frontendSettingsDirty_ |= squarePixels_ != squarePixels;
        squarePixels_ = squarePixels;
        updateFrame();
    }

    void updateWindowIcons(UINT dpi)
    {
        WTL::CIcon smallIcon, largeIcon;
        if (!smallIcon.LoadIcon(IDI_ACEMD, GetSystemMetricsForDpi(SM_CXSMICON, dpi), GetSystemMetricsForDpi(SM_CYSMICON, dpi))
            || !largeIcon.LoadIcon(IDI_ACEMD, GetSystemMetricsForDpi(SM_CXICON, dpi), GetSystemMetricsForDpi(SM_CYICON, dpi)))
            throw std::runtime_error("Could not load the application icon");
        SendMessage(WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon.m_hIcon));
        SendMessage(WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(largeIcon.m_hIcon));
        smallIcon_.Attach(smallIcon.Detach());
        largeIcon_.Attach(largeIcon.Detach());
    }

    void sizeWindow(int left, int top, UINT dpi = 0)
    {
        const auto width = static_cast<LONG>(displayWidth * windowScale_);
        const auto height = static_cast<LONG>(displayHeight * windowScale_);
        RECT bounds{0, 0, width, height};
        if (!AdjustWindowRectExForDpi(&bounds, windowedStyle, TRUE, GetExStyle(),
                dpi ? dpi : GetDpiForWindow(m_hWnd)))
            throw std::runtime_error("Could not calculate the display size");
        const auto outerWidth = bounds.right - bounds.left;
        const auto outerHeight = bounds.bottom - bounds.top;
        constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
        if (!SetWindowPos(nullptr, left, top, outerWidth, outerHeight, flags))
            throw std::runtime_error("Could not resize the window");
        // AdjustWindowRectExForDpi accounts for one menu row. Measure any wrapped rows.
        RECT client{};
        GetClientRect(&client);
        if (client.bottom != height
            && !SetWindowPos(nullptr, left, top, outerWidth, outerHeight + height - client.bottom, flags))
            throw std::runtime_error("Could not fit the window menu");
        Invalidate(FALSE);
    }

    void cycleWindowScale()
    {
        const auto next = windowScale_ % maxWindowScale + 1;
        frontendSettingsDirty_ = true;
        windowScale_ = next;
        RECT bounds{};
        GetWindowRect(&bounds);
        sizeWindow(bounds.left, bounds.top);
    }

    void sizeFullscreen()
    {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), &monitor))
            throw std::runtime_error("Could not read the fullscreen monitor size");
        const auto& bounds = monitor.rcMonitor;
        if (!SetWindowPos(HWND_TOP, bounds.left, bounds.top, bounds.right - bounds.left,
                bounds.bottom - bounds.top, SWP_FRAMECHANGED))
            throw std::runtime_error("Could not resize the fullscreen window");
        Invalidate(FALSE);
    }

    void toggleFullscreen()
    {
        if (fullscreen_) {
            if (!SetMenu(menu_))
                throw std::runtime_error("Could not restore the window menu");
            fullscreen_ = false;
            refreshClientCursor();
            SetWindowLongPtr(GWL_STYLE, windowedStyle | WS_VISIBLE);
            sizeWindow(windowedBounds_.left, windowedBounds_.top);
            ::DrawMenuBar(m_hWnd);
            updateFrame();
            return;
        }

        GetWindowRect(&windowedBounds_);
        if (!SetMenu(nullptr))
            throw std::runtime_error("Could not hide the fullscreen menu");
        fullscreen_ = true;
        SetWindowLongPtr(GWL_STYLE, WS_POPUP | WS_VISIBLE);
        sizeFullscreen();
        refreshClientCursor();
        updateFrame();
    }

    void refreshClientCursor()
    {
        POINT cursor{};
        if (::GetCursorPos(&cursor) && ::WindowFromPoint(cursor) == m_hWnd)
            ::SetCursor(fullscreen_ ? nullptr : ::LoadCursor(nullptr, IDC_ARROW));
    }

    void showFullscreenMenu(POINT position)
    {
        if (position.x == -1 && position.y == -1) {
            RECT bounds{};
            GetWindowRect(&bounds);
            position = {bounds.left + (bounds.right - bounds.left) / 2,
                bounds.top + (bounds.bottom - bounds.top) / 2};
        }

        WTL::CMenu menu(::CreatePopupMenu());
        if (!menu.m_hMenu || !AppendMenuW(menu, MF_STRING, fullscreenCommand, L"Exit fullscreen")
            || !AppendMenuW(menu, MF_STRING, exitApp, L"Exit"))
            throw std::runtime_error("Could not create the fullscreen menu");

        fullscreenMenuOpen_ = true;
        ::SetCursor(::LoadCursor(nullptr, IDC_ARROW));
        ::TrackPopupMenu(menu, TPM_RIGHTBUTTON, position.x, position.y, 0, m_hWnd, nullptr);
        fullscreenMenuOpen_ = false;
        refreshClientCursor();
    }

    struct Media {
        std::filesystem::path path;
        bool bios;
        std::optional<std::filesystem::path> disc;
    };

    struct MediaKeys {
        std::string battery, state, padProfile;
    };

    struct MediaDetails {
        std::wstring info, title;
    };

    std::unique_ptr<Machine> openMachine(const Media& media, MediaKeys& keys,
        std::optional<DiscImage> disc = {}, std::optional<RegisteredBios> verifiedBios = {}, MediaDetails* details = nullptr)
    {
        if (!disc && media.disc)
            disc.emplace(DiscImage::load(*media.disc));
        if (storage_ && media.bios) {
            keys.battery = verifiedBios ? verifiedBios->registration.digests.sha256 : mediaIdentity(media.path);
            keys.state = "cd:" + keys.battery;
            if (disc) {
                std::string discId;
                for (const auto& file : disc->files())
                    discId += ':' + mediaIdentity(file);
                keys.state += discId;
                keys.padProfile = "cd" + discId;
            }
        }
        std::unique_ptr<Machine> machine;
        if (media.bios) {
            auto bios = verifiedBios ? std::move(verifiedBios->image) : CdBios::load(media.path);
            if (details) {
                if (disc) {
                    details->info = L"Disc: " + media.disc->filename().wstring() + L"\n";
                    const auto region = disc->bootRegion();
                    CdSector header;
                    if (disc->tracks().front().data && disc->readData(disc->tracks().front().start, header)
                        && std::string_view(reinterpret_cast<const char*>(header.data() + 16), 14) == "SEGADISCSYSTEM")
                        details->info += describeHeader([&](unsigned address) { return header[16 + address]; },
                            &details->title, region == Region::japan);
                    else
                        details->info += L"Disc header: (Unknown)";
                    details->info += std::wstring(L"\nBoot region: ") + (region ? regionName(*region) : L"(Unknown)") + L"\n\n";
                }
                details->info += L"BIOS: " + media.path.filename().wstring() + L"\n"
                    + describeHeader([&](unsigned address) { return bios.read(address); })
                    + L"\nBIOS region: " + regionName(bios.region());
            }
            machine = std::make_unique<Machine>(std::move(bios), std::move(disc));
        } else {
            auto cartridge = Cartridge::load(media.path, sramSmoke_);
            if (storage_) {
                keys.battery = mediaIdentity(cartridge.romBytes());
                keys.state = "md:" + keys.battery;
                keys.padProfile = keys.state;
            }
            if (details) {
                const auto isDiscTrack = [&](unsigned offset) {
                    for (const auto ch : std::string_view("SEGADISCSYSTEM")) {
                        if (cartridge.read(offset++) != ch)
                            return false;
                    }
                    return true;
                };
                if (isDiscTrack(0) || isDiscTrack(16))
                    throw std::runtime_error("Open the disc's CUE or CHD file instead of the BIN track");
                const auto filename = media.path.filename().wstring();
                const auto entryName = cartridge.zipEntryName();
                if (entryName.empty())
                    details->info = L"Cartridge: " + filename + L"\n";
                else
                    details->info = L"ZIP archive: " + filename + L"\nZIP entry: " + displayZipEntryName(entryName) + L"\n";
                const auto region = cartridge.region();
                details->info += describeHeader([&](unsigned address) { return cartridge.read(address); },
                    &details->title, region == Region::japan || region == Region::japanPal);
            }
            machine = std::make_unique<Machine>(std::move(cartridge));
        }
        machine->enableInterlacedPresentation();
        machine->setAnalogSettings(analogSettings_);
        return machine;
    }

    void load(Media media, std::optional<DiscImage> disc = {}, std::optional<RegisteredBios> verifiedBios = {})
    {
        MediaKeys keys;
        MediaDetails details;
        auto machine = openMachine(media, keys, std::move(disc), std::move(verifiedBios), smoke_ ? nullptr : &details);
        auto name = details.title.empty() ? (media.disc ? *media.disc : media.path).filename().wstring()
                                          : std::move(details.title);
        auto kinds = defaultPadKinds_;
        const bool sameGame = !keys.padProfile.empty() && keys.padProfile == padProfileKey_;
        bool newProfile = false;
        if (!keys.padProfile.empty()) {
            if (sameGame) {
                kinds = configuredPadKinds_;
            } else if (const auto saved = storage_->padKinds(keys.padProfile)) {
                kinds = *saved;
            } else {
                PadProfileDialog settings{name, kinds};
                const auto result = DialogBoxParamW(_Module.GetResourceInstance(), MAKEINTRESOURCEW(IDD_PAD_PROFILE),
                    m_hWnd, padProfileDialog, reinterpret_cast<LPARAM>(&settings));
                if (result == -1)
                    throw std::runtime_error("Could not open the controller type dialog");
                if (result != IDOK)
                    return;
                kinds = settings.kinds;
                newProfile = true;
            }
        }
        Bytes baseline;
        Storage::StateSlots slots;
        if (storage_) {
            slots = storage_->stateSlots(keys.state);
            auto ram = machine->batteryRam();
            const auto kind = media.bios ? Storage::Kind::bram : Storage::Kind::sram;
            if (!ram.empty()) {
                if (media_ && media_->bios == media.bios && batteryKey_ == keys.battery) {
                    const auto current = machine_->batteryRam();
                    std::ranges::copy(current, ram.begin());
                    baseline.assign(current.begin(), current.end());
                } else if (auto saved = storage_->read(kind, keys.battery)) {
                    if (saved->size() != ram.size())
                        throw std::runtime_error("Database battery RAM size does not match the media");
                    std::ranges::copy(*saved, ram.begin());
                    baseline = std::move(*saved);
                } else {
                    auto legacy = media.path;
                    legacy += media.bios ? ".brm" : ".srm";
                    if (std::filesystem::exists(legacy)) {
                        loadSaveRam(legacy, ram, media.bios ? "BRAM" : "SRAM");
                    } else if (!media.bios)
                        baseline.assign(ram.begin(), ram.end());
                }
                machine->initializeBlankBram();
                machine->reset();
            }
        }
        auto cheats = sameGame ? cheats_ : keys.padProfile.empty() ? std::vector<Cheat>{}
                                                                  : storage_->readCheats(keys.padProfile);
        applyPadKinds(*machine, kinds);
        if (!saveGame())
            return;
        pause();
        machine_ = std::move(machine);
        media_ = std::move(media);
        batteryKey_ = std::move(keys.battery);
        stateKey_ = std::move(keys.state);
        padProfileKey_ = std::move(keys.padProfile);
        cheats_ = std::move(cheats);
        memorySearch_ = {};
        updateFramePatches();
        configuredPadKinds_ = kinds;
        padKindsDirty_ = newProfile;
        cheatsDirty_ = false;
        stateSlots_ = std::move(slots);
        stateSlot_ = 1;
        lastBattery_ = std::move(baseline);
        romName_ = std::move(name);
        SetWindowText((L"acemd | " + romName_).c_str());
        gameInfo_ = std::move(details.info);
        clearSlotNotice();
        updateFps(true);
        updateStateMenu();
        if (!smoke_ && (!media_->bios || media_->disc))
            start();
        else
            updateFrame();
    }

    void updateFramePatches()
    {
        framePatches_.clear();
        for (const auto& cheat : cheats_) {
            if (cheat.enabled && cheat.always)
                framePatches_.push_back(cheat.patch);
        }
    }

    void closeGame()
    {
        if (!machine_ || !saveGame())
            return;

        pause();
        machine_.reset();
        media_.reset();
        batteryKey_.clear();
        stateKey_.clear();
        padProfileKey_.clear();
        lastBattery_.clear();
        configuredPadKinds_ = defaultPadKinds_;
        cheats_.clear();
        framePatches_.clear();
        memorySearch_ = {};
        stateSlots_ = {};
        stateSlot_ = 1;
        romName_.clear();
        gameInfo_.clear();
        keyboard_.reset();
        inputShortcuts_.suspend();
        clearSlotNotice();
        updateFps(true);
        SetWindowText(L"acemd");
        updateStateMenu();
        updateFrame();
    }

    void openCheats(bool editor)
    {
        if (padProfileKey_.empty())
            return;
        const bool wasRunning = running_;
        pause();
        updateFrame();
        try {
            const auto previous = cheats_;
            showCheatDialog(m_hWnd, _Module.GetResourceInstance(), *machine_, *storage_, padProfileKey_, memorySearch_, cheats_, editor);
            cheatsDirty_ |= previous != cheats_;
        } catch (const std::runtime_error& error) {
            MessageBoxA(m_hWnd, error.what(), "Memory Search and Cheats", MB_OK | MB_ICONERROR);
        }
        updateFramePatches();
        if (wasRunning)
            start();
        else
            updateFrame();
    }

    void editPadKinds()
    {
        if (padProfileKey_.empty())
            return;
        PadProfileDialog settings{romName_, configuredPadKinds_, true};
        const auto result = DialogBoxParamW(_Module.GetResourceInstance(), MAKEINTRESOURCEW(IDD_PAD_PROFILE),
            m_hWnd, padProfileDialog, reinterpret_cast<LPARAM>(&settings));
        if (result == -1)
            throw std::runtime_error("Could not open the controller type dialog");
        if (result != IDOK)
            return;
        padKindsDirty_ |= configuredPadKinds_ != settings.kinds;
        configuredPadKinds_ = settings.kinds;
    }

    bool saveGame()
    {
        if (!machine_)
            return true;
        try {
            if (storage_) {
                const auto ram = machine_->batteryRam();
                const bool batteryChanged = !std::ranges::equal(ram, lastBattery_);
                if (!batteryChanged && !padKindsDirty_ && !cheatsDirty_)
                    return true;
                storage_->transaction([&] {
                    if (batteryChanged)
                        storage_->write(media_->bios ? Storage::Kind::bram : Storage::Kind::sram, batteryKey_, ram);
                    if (padKindsDirty_)
                        storage_->savePadKinds(padProfileKey_, configuredPadKinds_);
                    if (cheatsDirty_)
                        storage_->saveCheats(padProfileKey_, cheats_);
                });
                if (batteryChanged)
                    lastBattery_.assign(ram.begin(), ram.end());
                padKindsDirty_ = cheatsDirty_ = false;
            } else {
                machine_->savePersistentRam();
            }
            return true;
        } catch (const std::runtime_error& error) {
            if (smoke_)
                std::fprintf(stderr, "%s\n", error.what());
            else
                MessageBoxA(m_hWnd, error.what(), "Could not save game data", MB_OK | MB_ICONERROR);
            return false;
        }
    }

    bool saveSettings()
    {
        if (!storage_ || !frontendSettingsDirty_)
            return true;
        try {
            const std::array scale{static_cast<std::uint8_t>(windowScale_)};
            const std::array aspect{static_cast<std::uint8_t>(squarePixels_)};
            const auto audio = encodeAnalogSettings(analogSettings_);
            const Storage::Setting settings[]{
                {windowScaleKey, scale}, {pixelAspectKey, aspect},
                {analogProfileKey, {reinterpret_cast<const std::uint8_t*>(audio.data()), audio.size()}}
            };
            storage_->saveFrontendSettings(biosRegistrations_, encodeInputBindings(inputBindings_), settings);
            frontendSettingsDirty_ = false;
            return true;
        } catch (const std::runtime_error& error) {
            MessageBoxA(m_hWnd, error.what(), "Could not save acemd settings", MB_OK | MB_ICONERROR);
            return false;
        }
    }

    void quickState(bool save)
    {
        if (!storage_ || !machine_)
            return;
        try {
            if (save) {
                storage_->saveState(stateKey_, stateSlot_, machine_->saveState(stateKey_));
                refreshStateSlots();
                showSlotNotice(L"State saved");
            } else if (const auto bytes = storage_->readState(stateKey_, stateSlot_)) {
                const bool resume = running_;
                const bool legacy = isLegacyState(*bytes);
                if (legacy)
                    convertLegacyState(*bytes);
                const bool upgrade = !legacy && machine_->loadState(*bytes, stateKey_);
                pause();
                if (resume)
                    start();
                if (upgrade)
                    storage_->updateStateSnapshot(stateKey_, stateSlot_, machine_->saveState(stateKey_));
                showSlotNotice(L"State loaded");
            } else {
                showSlotNotice(L"No saved state");
            }
        } catch (const std::runtime_error& error) {
            clearSlotNotice();
            MessageBoxA(m_hWnd, error.what(), "Quick save / load", MB_OK | MB_ICONERROR);
            lastTick_ = std::chrono::steady_clock::now();
        }
        updateFrame();
    }

    void convertLegacyState(std::span<const std::uint8_t> bytes)
    {
        showSlotNotice(L"Converting old state (Esc cancels)");
        UpdateWindow();
        const auto cursor = ::SetCursor(LoadCursor(nullptr, IDC_WAIT));
        struct Cursor { HCURSOR old; ~Cursor() { ::SetCursor(old); } } waitCursor{cursor};
        MediaKeys keys;
        auto machine = openMachine(*media_, keys);
        if (keys.state != stateKey_)
            throw std::runtime_error("Media changed since it was opened");
        loadLegacyState(*machine, bytes, [] { return (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0; });
        storage_->updateStateSnapshot(stateKey_, stateSlot_, machine->saveState(stateKey_));
        machine_ = std::move(machine);
    }

    void openImage(const std::filesystem::path& path)
    {
        const auto extension = path.extension().wstring();
        const auto is = [&](const wchar_t* expected) {
            return CompareStringOrdinal(extension.c_str(), -1, expected, -1, TRUE) == CSTR_EQUAL;
        };
        if (is(L".cue") || is(L".chd"))
            openDiscImage(path);
        else if (is(L".bin") || is(L".md") || is(L".gen") || is(L".zip"))
            load({path, false, std::nullopt});
        else
            throw std::runtime_error("Choose a Mega Drive ROM (.bin, .md, .gen, .zip) or Mega CD disc (.cue, .chd)");
    }

    void openDroppedImage(HDROP drop)
    {
        struct DropHandle {
            HDROP handle;
            ~DropHandle() { ::DragFinish(handle); }
        } data{drop};
        POINT point{};
        if (!::DragQueryPoint(drop, &point) || ::DragQueryFileW(drop, 0xffffffff, nullptr, 0) != 1)
            return;

        const auto length = ::DragQueryFileW(drop, 0, nullptr, 0);
        if (length == 0)
            return;
        std::wstring filename(length + 1, L'\0');
        if (::DragQueryFileW(drop, 0, filename.data(), length + 1) != length)
            return;
        filename.resize(length);
        try {
            openImage(filename);
        } catch (const std::runtime_error& error) {
            MessageBoxA(m_hWnd, error.what(), "Could not load image", MB_OK | MB_ICONERROR);
        }
    }

    void chooseImage()
    {
        constexpr wchar_t filter[] = L"Mega Drive and Mega CD games\0*.bin;*.md;*.gen;*.zip;*.cue;*.chd\0"
            L"Mega Drive ROMs\0*.bin;*.md;*.gen;*.zip\0Mega CD discs\0*.cue;*.chd\0";
        try {
            if (const auto path = chooseImageFile(m_hWnd, filter))
                openImage(*path);
        } catch (const std::runtime_error& error) {
            MessageBoxA(m_hWnd, error.what(), "Could not load image", MB_OK | MB_ICONERROR);
        }
    }

    void openDiscImage(const std::filesystem::path& path)
    {
        auto disc = DiscImage::load(path);
        const auto region = disc.bootRegion();
        std::filesystem::path unavailable;
        if (storage_ && region) {
            for (const auto& entry : biosRegistrations_) {
                if (entry.region != *region)
                    continue;
                std::optional<RegisteredBios> candidate;
                try {
                    candidate.emplace(inspectBios(entry.path));
                } catch (const std::runtime_error&) {
                    // A moved or unreadable entry does not prevent trying the next BIOS for this region.
                }
                if (candidate && candidate->registration.region == entry.region
                    && candidate->registration.digests == entry.digests) {
                    load({entry.path, true, path}, std::move(disc), std::move(candidate));
                    return;
                }
                if (unavailable.empty())
                    unavailable = entry.path;
            }
        }
        std::wstring message = region ? std::wstring(L"No available BIOS is registered for ") + regionName(*region) + L"."
            : L"The disc's boot region could not be determined.";
        if (!unavailable.empty())
            message += L"\n\nUnavailable registered BIOS:\n" + unavailable.wstring();
        message += L"\n\nUse File > Setting... > Mega CD BIOS to register a BIOS. "
            L"To select one explicitly, start acemd with --bios BIOS --disc DISC.";
        ::MessageBoxW(m_hWnd, message.c_str(), L"Open Disc", MB_OK | MB_ICONINFORMATION);
    }

    void start()
    {
        if (!machine_ || running_)
            return;
        if (!smoke_ || audioSmoke_) {
            try {
                audio_.emplace();
            } catch (const std::runtime_error& error) {
                if (audioSmoke_)
                    throw;
                OutputDebugStringA(error.what());
            }
        }
        running_ = true;
        startDrive();
        updateFrame();
    }

    void startDrive()
    {
        lastTick_ = std::chrono::steady_clock::now();
        lastFastFrame_ = lastTick_;
        tickRemainder_ = 0;
        if (!fastForward_) {
            if (!driveTimer_)
                driveTimer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                    TIMER_MODIFY_STATE | SYNCHRONIZE));
            if (!driveTimer_)
                throw std::runtime_error("Could not create the high-resolution frame timer");
            armFrameTimer();
        }
        PostMessage(WM_NULL); // Wake WTL even when Run was invoked by a sent message.
        updateFps(true);
    }

    void armFrameTimer()
    {
        const auto remainingTicks = machine_->nextVideoFrameTick() - machine_->diagnostics().ticks;
        const auto hz = machine_->clockHz();
        const auto scaled = static_cast<std::int64_t>(remainingTicks) * nanosPerSecond - tickRemainder_;
        const auto deadline = lastTick_ + std::chrono::nanoseconds((scaled + hz - 1) / hz);
        using TimerUnits = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<std::int64_t>(1, std::chrono::ceil<TimerUnits>(deadline - std::chrono::steady_clock::now()).count());
        if (!SetWaitableTimer(driveTimer_.get(), &due, 0, nullptr, nullptr, FALSE))
            throw std::runtime_error("Could not schedule the next frame");
    }

    void pause()
    {
        if (running_ && driveTimer_)
            CancelWaitableTimer(driveTimer_.get());
        running_ = false;
        audio_.reset();
        updateFps(true);
    }

    void toggleFastForward()
    {
        fastForward_ = !fastForward_;
        if (running_) {
            if (driveTimer_)
                CancelWaitableTimer(driveTimer_.get());
            machine_->clearAudioFrames();
            if (audio_) {
                try {
                    audio_->flush();
                } catch (const std::runtime_error& error) {
                    OutputDebugStringA(error.what());
                    audio_.reset();
                }
            }
            startDrive();
        }
        updateFrame();
    }

    void updateFps(bool reset = false)
    {
        const auto now = std::chrono::steady_clock::now();
        if (!fpsVisible_ || !machine_ || !running_) {
            fpsText_ = fpsVisible_ && machine_ ? "FPS 0.0" : "";
        } else if (reset) {
            fpsText_.clear();
            fpsSampleTime_ = now;
            fpsSampleFrames_ = machine_->frame().number;
        } else if (now - fpsSampleTime_ >= std::chrono::seconds(1)) {
            const auto frames = machine_->frame().number;
            const auto fps = (frames - fpsSampleFrames_) / std::chrono::duration<double>(now - fpsSampleTime_).count();
            fpsText_ = std::format("FPS {:.1f}", fps);
            fpsSampleTime_ = now;
            fpsSampleFrames_ = frames;
        }
    }

    std::uint32_t pollPlayerOne()
    {
        const auto input = inputShortcuts_.update(inputBindings_.shortcuts,
            pollXInput(inputBindings_.pads.front().slot), shortcutsActive_ && IsWindowEnabled());
        if (input.action) {
            switch (*input.action) {
            case XInputAction::fastForward: toggleFastForward(); break;
            case XInputAction::fullscreen: toggleFullscreen(); break;
            case XInputAction::save: quickState(true); break;
            case XInputAction::load: quickState(false); break;
            case XInputAction::previousSlot:
                selectStateSlot(stateSlot_ > 1 ? stateSlot_ - 1 : Storage::stateSlotCount);
                break;
            case XInputAction::nextSlot:
                selectStateSlot(stateSlot_ < Storage::stateSlotCount ? stateSlot_ + 1 : 1);
                break;
            }
        }
        return input.gamepad;
    }

    void tick()
    {
        const auto initialFrame = machine_->frame().number;
        const auto& first = inputBindings_.pads.front();
        const auto& second = inputBindings_.pads.back();
        const auto firstGamepad = inputSmoke_ ? 0 : pollPlayerOne();
        const auto secondGamepad = inputSmoke_ ? 0 : pollXInput(second.slot);
        machine_->setPadButtons(0, mappedButtons(first, keyboard_, firstGamepad));
        machine_->setPadButtons(1, mappedButtons(second, keyboard_, secondGamepad));
        keyboard_.reset(VK_PAUSE); // The Pause key can arrive without a key-up message.
        const auto now = std::chrono::steady_clock::now();
        std::uint64_t ticks = machine_->clockHz() / refreshHz;
        if (!fastForward_ && (!smoke_ || audioSmoke_)) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - lastTick_).count();
            // Large host stalls leave emulation paused beyond the catch-up budget.
            const auto scaled = std::min<std::int64_t>(elapsed, 100'000'000) * machine_->clockHz() + tickRemainder_;
            ticks = scaled / nanosPerSecond;
            tickRemainder_ = scaled % nanosPerSecond;
        }
        lastTick_ = now;
        machine_->runUntil(machine_->diagnostics().ticks + ticks, framePatches_);
        if (audio_) {
            try {
                const auto samples = machine_->audioFrames();
                if (cdAudioSmoke_ && std::ranges::any_of(samples, [](auto pcm) { return pcm.right < 0; }))
                    cdAudioSeen_ = true;
                audio_->submit(samples);
            } catch (const std::runtime_error& error) {
                if (audioSmoke_)
                    throw;
                OutputDebugStringA(error.what());
                audio_.reset();
            }
        }
        machine_->clearAudioFrames();
        const auto state = machine_->diagnostics();
        if (state.mainStatus == CpuStatus::fault || state.soundFault || (state.cd && state.cd->fault)) {
            if (smoke_)
                throw std::runtime_error("A CPU faulted while running the synthetic ROM");
            pause();
        }
        if (running_ && fastForward_) {
            const auto now = std::chrono::steady_clock::now();
            if (now - lastFastFrame_ < std::chrono::milliseconds(1000 / refreshHz))
                return;
            lastFastFrame_ = now;
        }
        if (fpsVisible_)
            updateFps();
        if (smoke_ || fastForward_ || !running_ || machine_->frame().number != initialFrame)
            updateFrame();

        if (smoke_) {
            const auto& frame = machine_->frame();
            if (cdAudioSmoke_) {
                if (!cdAudioSeen_ || machine_->workRam().front() != 0x8d || !audio_->playedSignal())
                    return;
                std::fputs("WASAPI playback clock passed submitted Mega CD audio\n", stderr);
                exitCode_ = 0;
                PostMessage(WM_CLOSE);
                return;
            }
            if (biosSmoke_) {
                const auto pixels = frame.visiblePixels();
                if (state.cd->reset || state.cd->busRequested || state.cd->cycles == 0
                    || state.cd->subFlags == 0 || frame.number < 180
                    || std::ranges::all_of(pixels, [&](auto pixel) { return pixel == pixels.front(); }))
                    return;
                if (!IsWindowVisible() || !presenter_->present(frame, true))
                    throw std::runtime_error("Visible BIOS presentation failed");
                std::fprintf(stderr, "Mega CD BIOS displayed frame %llu with %llu sub-CPU cycles\n",
                    static_cast<unsigned long long>(frame.number), static_cast<unsigned long long>(state.cd->cycles));
                exitCode_ = 0;
                PostMessage(WM_CLOSE);
                return;
            }
            if (expected_ && !sramSmoke_ && frame.number < 2)
                return;
            const auto ram = machine_->workRam();
            if (audioSmoke_ && (ram[0x13] != 0x56 || !audio_->playedSignal()))
                return;
            const bool expectedRom = sramSmoke_ ? ram[0] == *expected_ && ram[12] == 0x12 && ram[7] == 0x5a
                : audioSmoke_ ? ram[0] == 0xa4 && ram[1] == 0x80 && ram[0x12] == 3
                : inputSmoke_
                ? ram[0] == 0xa5 && ram[0x31] == 0x66 && ram[0x24] == 0x33
                    && ram[0x21] == (checkedPress_ ? 0x33 : 0x23) && ram[0x23] == (checkedPress_ ? 0x7f : 0x7b)
                : expected_ ? frame.hash() == *expected_ : ram[0] == 0x4d;
            if (state.mainStatus != CpuStatus::stopped || !expectedRom) {
                std::fprintf(stderr, "Synthetic ROM state: PC=%06x RAM[0]=%02x RAM[7]=%02x RAM[12]=%02x\n",
                    state.mainPc, static_cast<unsigned>(ram[0]), static_cast<unsigned>(ram[7]),
                    static_cast<unsigned>(ram[12]));
                throw std::runtime_error("Synthetic ROM did not reach its expected state");
            }
            if (!sramSmoke_ && (!IsWindowVisible() || !presenter_->present(frame, true)))
                throw std::runtime_error("Visible D3D11 presentation failed");
            if (inputSmoke_ && !checkedPress_) {
                SendMessage(WM_KEYUP, 'Z', 0);
                SendMessage(WM_KEYUP, 'Q', 0);
                checkedPress_ = true;
                machine_->reset();
                return;
            }
            if (audioSmoke_)
                std::fputs("WASAPI playback clock passed submitted synthetic PCM\n", stderr);
            exitCode_ = 0;
            PostMessage(WM_CLOSE);
        }
    }

    void updateFrame()
    {
        EnableMenuItem(fileMenu_, closeGameCommand, MF_BYCOMMAND | (machine_ ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(fileMenu_, editButtons, MF_BYCOMMAND | (padProfileKey_.empty() ? MF_GRAYED : MF_ENABLED));
        EnableMenuItem(fileMenu_, settingsCommand, MF_BYCOMMAND | (storage_ ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(fileMenu_, fileStateMenuPosition, MF_BYPOSITION | (storage_ && machine_ ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(emulationMenu_, pauseRom, MF_BYCOMMAND | (machine_ ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(emulationMenu_, resetRom, MF_BYCOMMAND | (machine_ ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(emulationMenu_, searchMemoryCommand, MF_BYCOMMAND | (padProfileKey_.empty() ? MF_GRAYED : MF_ENABLED));
        EnableMenuItem(emulationMenu_, editCheatsCommand, MF_BYCOMMAND | (padProfileKey_.empty() ? MF_GRAYED : MF_ENABLED));
        CheckMenuItem(emulationMenu_, pauseRom, MF_BYCOMMAND | (machine_ && !running_ ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(emulationMenu_, fastForwardCommand, MF_BYCOMMAND | (fastForward_ ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(emulationMenu_, fullscreenCommand, MF_BYCOMMAND | (fullscreen_ ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuRadioItem(viewMenu_, pixelAspect, screenAspect, squarePixels_ ? pixelAspect : screenAspect, MF_BYCOMMAND);
        EnableMenuItem(helpMenu_, gameInfo, MF_BYCOMMAND | (machine_ ? MF_ENABLED : MF_GRAYED));
        Invalidate(FALSE);
    }

    std::optional<Presenter> presenter_;
    HMENU menu_{};
    HMENU fileMenu_{}, stateMenu_{}, emulationMenu_{}, viewMenu_{}, helpMenu_{};
    RECT windowedBounds_{};
    WTL::CIcon smallIcon_, largeIcon_;
    unsigned windowScale_ = 1;
    bool fullscreen_{};
    bool fullscreenMenuOpen_{};
    bool squarePixels_{};
    AnalogSettings analogSettings_{};
    std::optional<AudioOutput> audio_;
    std::unique_ptr<Machine> machine_;
    std::unique_ptr<void, decltype(&CloseHandle)> driveTimer_{nullptr, CloseHandle};
    std::optional<Storage> storage_;
    std::vector<BiosRegistration> biosRegistrations_;
    bool frontendSettingsDirty_{};
    std::optional<Media> media_;
    std::string batteryKey_, stateKey_, padProfileKey_;
    Storage::StateSlots stateSlots_;
    bool padKindsDirty_{}, cheatsDirty_{};
    MemorySearch memorySearch_;
    std::vector<Cheat> cheats_;
    std::vector<RamPatch> framePatches_;
    unsigned stateSlot_ = 1;
    std::wstring slotNotice_;
    Bytes lastBattery_;
    std::chrono::steady_clock::time_point lastTick_;
    std::chrono::steady_clock::time_point lastFastFrame_;
    std::chrono::steady_clock::time_point fpsSampleTime_;
    std::uint64_t fpsSampleFrames_{};
    std::string fpsText_;
    std::int64_t tickRemainder_{};
    std::wstring romName_, gameInfo_;
    const VideoFrame idleFrame_;
    PadKinds defaultPadKinds_{PadKind::six, PadKind::three};
    PadKinds configuredPadKinds_ = defaultPadKinds_;
    InputBindings inputBindings_ = defaultInputBindings();
    XInputShortcuts inputShortcuts_;
    HeldKeys keyboard_;
    bool shortcutsActive_{};
    bool running_{};
    bool fastForward_{};
    bool fpsVisible_{};
    bool smoke_{};
    bool inputSmoke_{};
    bool audioSmoke_{};
    bool sramSmoke_{};
    bool checkedPress_{};
    std::optional<std::uint64_t> expected_;
    bool biosSmoke_{};
    bool cdAudioSmoke_{}, cdAudioSeen_{};
    int exitCode_{};
};

class EmulationLoop : public WTL::CMessageLoop {
public:
    Window* window{};

    BOOL OnIdle(int) override { return window && window->stepWhenIdle(); }
    BOOL IsIdleMessage(MSG* message) const override
    {
        return message->message == WM_PAINT || CMessageLoop::IsIdleMessage(message);
    }
};

} // namespace
} // namespace acemd::win32

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool smoke = false;
    try {
        int argc = 0;
        const auto freeArgs = [](wchar_t** value) { LocalFree(value); };
        std::unique_ptr<wchar_t*, decltype(freeArgs)> args(CommandLineToArgvW(GetCommandLineW(), &argc), freeArgs);
        if (!args)
            throw std::runtime_error("Could not read the command line");

        auto* argv = args.get();
        std::filesystem::path database;
        if (argc > 1 && std::wstring_view(argv[1]) == L"--db") {
            if (argc < 3 || !*argv[2])
                throw std::runtime_error("Missing database path");
            database = argv[2];
            argc -= 2;
            argv += 2;
        }
        const std::wstring_view option = argc > 1 ? argv[1] : L"";
        const bool inputSmoke = option == L"--smoke-input";
        const bool cdAudioSmoke = option == L"--smoke-cd-audio";
        const bool audioSmoke = option == L"--smoke-audio" || cdAudioSmoke;
        const bool sramSmoke = option == L"--smoke-sram";
        const bool biosSmoke = option == L"--smoke-bios";
        const bool bios = option == L"--bios" || biosSmoke || cdAudioSmoke;
        const bool mounted = option == L"--bios" && argc == 5 && std::wstring_view(argv[3]) == L"--disc";
        smoke = option == L"--smoke" || inputSmoke || audioSmoke || sramSmoke || biosSmoke;
        if ((cdAudioSmoke && argc != 4) || (!cdAudioSmoke && (inputSmoke || audioSmoke || bios) && argc != 3 && !mounted)
            || (smoke && (argc < 3 || argc > 4))
            || (sramSmoke && argc != 4) || (!smoke && !bios && argc > 2))
            throw std::runtime_error("Usage: acemd [--db DATABASE] [ROM | --bios BIOS [--disc CUE_OR_CHD]]");
        const auto path = argc > 1 ? std::filesystem::path(argv[smoke || bios ? 2 : 1]) : std::filesystem::path{};
        std::optional<std::uint64_t> expected;
        if (smoke && argc == 4 && !cdAudioSmoke) {
            const auto text = std::filesystem::path(argv[3]).string();
            std::uint64_t value{};
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
            if (error != std::errc{} || end != text.data() + text.size() || (sramSmoke && value > 0xff))
                throw std::runtime_error("Invalid expected frame hash or SRAM byte");
            expected = value;
        }

        if (FAILED(_Module.Init(nullptr, instance)))
            throw std::runtime_error("Could not initialize WTL");
        struct ModuleLifetime { ~ModuleLifetime() { _Module.Term(); } } module;
        acemd::win32::EmulationLoop loop;
        if (!_Module.AddMessageLoop(&loop))
            throw std::runtime_error("Could not register the WTL message loop");
        struct LoopLifetime { ~LoopLifetime() { _Module.RemoveMessageLoop(); } } messageLoop;

        struct AudioApartment {
            bool initialized{};
            ~AudioApartment() { if (initialized) CoUninitialize(); }
        } apartment;
        if (!smoke || audioSmoke) {
            if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
                throw std::runtime_error("Could not initialize COM for WASAPI");
            apartment.initialized = true;
        }
        auto window = std::make_unique<acemd::win32::Window>(
            smoke, inputSmoke, audioSmoke, sramSmoke, biosSmoke, cdAudioSmoke, expected, database);
        loop.window = window.get();
        const auto cue = mounted || cdAudioSmoke ? std::optional{std::filesystem::path(argv[cdAudioSmoke ? 3 : 4])} : std::nullopt;
        window->show(smoke ? SW_SHOWNORMAL : showCommand, path, bios, cue);
        return loop.Run();
    } catch (const std::exception& error) {
        if (smoke)
            std::fprintf(stderr, "%s\n", error.what());
        else
            MessageBoxA(nullptr, error.what(), "acemd startup error", MB_OK | MB_ICONERROR);
        return 1;
    }
}
