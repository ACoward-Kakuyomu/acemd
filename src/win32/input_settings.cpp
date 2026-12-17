#include "input_settings.h"

#include <commctrl.h>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace acemd::win32 {
namespace {

constexpr UINT_PTR buttonCaptureTimer = 1;

void addChoice(HWND dialog, int control, const wchar_t* text)
{
    if (SendDlgItemMessageW(dialog, control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text)) < 0)
        throw std::runtime_error("Could not fill the input settings list");
}

std::wstring keyName(KeyboardKey key)
{
    if (!key)
        return L"(Unassigned)";
    if (key == VK_NUMLOCK)
        return L"Num Lock";
    if (key == VK_PAUSE)
        return L"Pause";
    if (key == keypadEnter)
        return L"Num Enter";
    if (key == VK_DECIMAL)
        return L"Num Decimal";
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)
        return L"Num " + std::to_wstring(key - VK_NUMPAD0);
    const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    const bool navigation = (key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT;
    const bool extended = navigation || (scan & 0xff00) == 0xe000;
    const auto packed = static_cast<LONG>(((scan & 0xff) << 16) | (extended ? 1u << 24 : 0u));
    wchar_t name[64]{};
    if (GetKeyNameTextW(packed, name, static_cast<int>(std::size(name))) > 0)
        return name;
    return L"Key " + std::to_wstring(key);
}

const wchar_t* buttonName(std::uint32_t mask)
{
    const auto choices = xinputChoices();
    return std::ranges::find(choices, mask, &XInputChoice::mask)->name;
}

bool shortcutField(int control)
{
    return control >= IDC_INPUT_SHORTCUT_BASE
        && control < IDC_INPUT_SHORTCUT_BASE + static_cast<int>(stateShortcutActions.size());
}

bool buttonField(int control)
{
    return shortcutField(control) || (control >= IDC_INPUT_BUTTON_BASE
        && control < IDC_INPUT_BUTTON_BASE + static_cast<int>(std::size(padControls) - firstActionControl));
}

unsigned player(HWND dialog)
{
    return SendDlgItemMessageW(dialog, IDC_INPUT_PLAYER, CB_GETCURSEL, 0, 0) == 1 ? 1 : 0;
}

bool editingXInput(HWND dialog)
{
    return SendDlgItemMessageW(dialog, IDC_INPUT_SOURCE, CB_GETCURSEL, 0, 0) == 1;
}

const wchar_t* stickPressConflict(const InputBindings& bindings)
{
    const auto& buttons = bindings.pads.front().buttons;
    return std::ranges::any_of(buttons, [](auto mask) { return (mask & reservedStickPresses) != 0; })
        ? L"Conflict: Stick press shortcuts override 1P game buttons." : L"";
}

void showConflicts(HWND dialog, const InputBindings& bindings)
{
    std::wstring warning = stickPressConflict(bindings);
    const auto& shortcuts = bindings.shortcuts;
    if (std::ranges::any_of(shortcuts, [&](auto mask) { return mask && std::ranges::count(shortcuts, mask) > 1; })) {
        if (!warning.empty())
            warning += L'\n';
        warning += L"Conflict: Shared state buttons use Save > Load > Previous > Next.";
    }
    SetDlgItemTextW(dialog, IDC_INPUT_SHORTCUT_CONFLICT, warning.c_str());
}

void refresh(HWND dialog, const InputBindings& bindings)
{
    const auto port = player(dialog);
    const auto& pad = bindings.pads[port];
    const auto xinput = editingXInput(dialog);
    const auto visibility = xinput ? SW_SHOW : SW_HIDE;
    ShowWindow(GetDlgItem(dialog, IDC_INPUT_SLOT_LABEL), visibility);
    ShowWindow(GetDlgItem(dialog, IDC_INPUT_SLOT), visibility);
    SendDlgItemMessageW(dialog, IDC_INPUT_SLOT, CB_SETCURSEL, pad.slot, 0);
    SetDlgItemTextW(dialog, IDC_INPUT_HELP, xinput ? L"Press a controller button. Delete clears it. D-pad and left stick are fixed."
        : L"Press a key to assign it. Delete clears the assignment.");
    SetDlgItemTextW(dialog, IDC_INPUT_STATUS, xinput && port == 0 ? stickPressConflict(bindings) : L"");
    for (unsigned i = 0; i < pad.keys.size(); ++i) {
        ShowWindow(GetDlgItem(dialog, IDC_INPUT_LABEL_BASE + i), xinput ? SW_HIDE : SW_SHOW);
        ShowWindow(GetDlgItem(dialog, IDC_INPUT_KEY_BASE + i), xinput ? SW_HIDE : SW_SHOW);
        SetDlgItemTextW(dialog, IDC_INPUT_KEY_BASE + i, keyName(pad.keys[i]).c_str());
    }
    for (unsigned i = 0; i < pad.buttons.size(); ++i) {
        const auto field = GetDlgItem(dialog, IDC_INPUT_BUTTON_BASE + i);
        ShowWindow(GetDlgItem(dialog, IDC_INPUT_BUTTON_LABEL_BASE + i), visibility);
        ShowWindow(field, visibility);
        SetWindowTextW(field, buttonName(pad.buttons[i]));
        EnableWindow(field, pad.slot != disabledXInput);
    }
    ShowWindow(GetDlgItem(dialog, IDC_INPUT_SHORTCUTS), xinput && port == 0 ? SW_SHOW : SW_HIDE);
}

void refreshShortcuts(HWND dialog, const InputBindings& bindings)
{
    for (unsigned i = 0; i < bindings.shortcuts.size(); ++i)
        SetDlgItemTextW(dialog, IDC_INPUT_SHORTCUT_BASE + i, buttonName(bindings.shortcuts[i]));
    SetDlgItemTextW(dialog, IDC_INPUT_STATUS, L"");
    showConflicts(dialog, bindings);
}

void assignButton(HWND dialog, HWND field, InputSettings& settings, std::uint32_t button)
{
    const auto control = GetDlgCtrlID(field);
    if (shortcutField(control)) {
        if (button & reservedStickPresses) {
            SetDlgItemTextW(dialog, IDC_INPUT_STATUS, L"Conflict: Stick presses already have fixed shortcuts.");
            return;
        }
        settings.bindings.shortcuts[control - IDC_INPUT_SHORTCUT_BASE] = button;
        SetDlgItemTextW(dialog, IDC_INPUT_STATUS, L"");
        showConflicts(dialog, settings.bindings);
    } else {
        const auto port = player(dialog);
        settings.bindings.pads[port].buttons[control - IDC_INPUT_BUTTON_BASE] = button;
        SetDlgItemTextW(dialog, IDC_INPUT_STATUS, port == 0 ? stickPressConflict(settings.bindings) : L"");
    }
    SetWindowTextW(field, buttonName(button));
    SetFocus(GetNextDlgTabItem(dialog, field, FALSE));
}

LRESULT CALLBACK captureKey(HWND field, UINT message, WPARAM key, LPARAM detail, UINT_PTR id, DWORD_PTR owner)
{
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(field, captureKey, id);
    const auto control = GetDlgCtrlID(field);
    const auto gamepad = buttonField(control);
    if (message == WM_GETDLGCODE && detail) {
        const auto& next = *reinterpret_cast<const MSG*>(detail);
        if (next.message == WM_KEYDOWN
            && (gamepad ? keyboardKey(next.wParam, next.lParam) == VK_DELETE
                : next.wParam != VK_TAB && next.wParam != VK_ESCAPE))
            return DefSubclassProc(field, message, key, detail) | DLGC_WANTMESSAGE;
    }
    if (message == WM_CHAR)
        return 0;
    if (message == WM_KEYDOWN && key != VK_TAB && key != VK_ESCAPE) {
        if (detail & (LPARAM{1} << 30))
            return 0;
        const auto dialog = GetParent(field);
        const auto physicalKey = keyboardKey(key, detail);
        auto& settings = *reinterpret_cast<InputSettings*>(owner);
        if (gamepad) {
            if (physicalKey == VK_DELETE) {
                assignButton(dialog, field, settings, 0);
                return 0;
            }
            return DefSubclassProc(field, message, key, detail);
        }
        if (physicalKey == VK_DELETE || assignableKey(physicalKey)) {
            auto& keys = settings.bindings.pads[player(dialog)].keys;
            const auto index = static_cast<unsigned>(control - IDC_INPUT_KEY_BASE);
            keys[index] = physicalKey == VK_DELETE ? 0 : physicalKey;
            SetWindowTextW(field, keyName(keys[index]).c_str());
            SetDlgItemTextW(dialog, IDC_INPUT_STATUS, L"");
            SetFocus(GetNextDlgTabItem(dialog, field, FALSE));
        } else {
            SetDlgItemTextW(dialog, IDC_INPUT_STATUS, L"This key is reserved.");
        }
        return 0;
    }
    return DefSubclassProc(field, message, key, detail);
}

bool captureControllerButton(HWND dialog, UINT message, WPARAM wparam, InputSettings& settings, unsigned slot)
{
    if (message == WM_TIMER && wparam == buttonCaptureTimer) {
        const auto field = GetFocus();
        if (field && GetParent(field) == dialog && buttonField(GetDlgCtrlID(field))) {
            if (const auto button = settings.capture.update(pollXInput(slot)))
                assignButton(dialog, field, settings, button);
        }
        return true;
    }
    if (message != WM_COMMAND || !buttonField(LOWORD(wparam)))
        return false;
    if (HIWORD(wparam) == EN_SETFOCUS) {
        settings.capture.begin(pollXInput(slot));
        if (!SetTimer(dialog, buttonCaptureTimer, 16, nullptr))
            throw std::runtime_error("Could not start controller button capture");
    } else if (HIWORD(wparam) == EN_KILLFOCUS) {
        KillTimer(dialog, buttonCaptureTimer);
    } else {
        return false;
    }
    return true;
}

INT_PTR CALLBACK shortcutSettingsProcedure(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    try {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(dialog, DWLP_USER, lparam);
            auto& bindings = reinterpret_cast<InputSettings*>(lparam)->bindings;
            const bool enabled = bindings.pads.front().slot != disabledXInput;
            for (unsigned i = 0; i < bindings.shortcuts.size(); ++i) {
                const auto field = GetDlgItem(dialog, IDC_INPUT_SHORTCUT_BASE + i);
                if (!SetWindowSubclass(field, captureKey, 1, lparam))
                    throw std::runtime_error("Could not initialize the XInput shortcut field");
                EnableWindow(field, enabled);
            }
            if (!enabled)
                SetDlgItemTextW(dialog, IDC_INPUT_HELP, L"Select an XInput slot for 1P to assign buttons.");
            refreshShortcuts(dialog, bindings);
            return TRUE;
        }
        if (message != WM_COMMAND && message != WM_TIMER)
            return FALSE;
        auto& settings = *reinterpret_cast<InputSettings*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (captureControllerButton(dialog, message, wparam, settings, settings.bindings.pads.front().slot))
            return TRUE;
        if (message != WM_COMMAND)
            return FALSE;
        switch (LOWORD(wparam)) {
        case IDC_INPUT_DEFAULTS:
            settings.bindings.shortcuts = defaultInputBindings().shortcuts;
            refreshShortcuts(dialog, settings.bindings);
            return TRUE;
        case IDOK: case IDCANCEL:
            EndDialog(dialog, LOWORD(wparam));
            return TRUE;
        default:
            return FALSE;
        }
    } catch (const std::exception& error) {
        MessageBoxA(dialog, error.what(), "XInput Shortcuts", MB_OK | MB_ICONERROR);
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
}

INT_PTR CALLBACK inputSettingsProcedure(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    try {
        if (message == WM_INITDIALOG) {
            const auto data = reinterpret_cast<const PROPSHEETPAGEW*>(lparam)->lParam;
            SetWindowLongPtrW(dialog, DWLP_USER, data);
            auto& bindings = reinterpret_cast<InputSettings*>(data)->bindings;
            addChoice(dialog, IDC_INPUT_PLAYER, L"1P");
            addChoice(dialog, IDC_INPUT_PLAYER, L"2P");
            addChoice(dialog, IDC_INPUT_SOURCE, L"Keyboard");
            addChoice(dialog, IDC_INPUT_SOURCE, L"XInput");
            SendDlgItemMessageW(dialog, IDC_INPUT_PLAYER, CB_SETCURSEL, 0, 0);
            SendDlgItemMessageW(dialog, IDC_INPUT_SOURCE, CB_SETCURSEL, 0, 0);
            for (unsigned slot = 1; slot <= XUSER_MAX_COUNT; ++slot)
                addChoice(dialog, IDC_INPUT_SLOT, std::to_wstring(slot).c_str());
            addChoice(dialog, IDC_INPUT_SLOT, L"Disabled");
            for (unsigned i = 0; i < std::size(padControls); ++i) {
                SetDlgItemTextW(dialog, IDC_INPUT_LABEL_BASE + i, padControls[i].name);
                if (!SetWindowSubclass(GetDlgItem(dialog, IDC_INPUT_KEY_BASE + i), captureKey, 1, data))
                    throw std::runtime_error("Could not initialize the keyboard binding field");
            }
            for (unsigned i = 0; i < bindings.pads.front().buttons.size(); ++i) {
                SetDlgItemTextW(dialog, IDC_INPUT_BUTTON_LABEL_BASE + i, padControls[firstActionControl + i].name);
                if (!SetWindowSubclass(GetDlgItem(dialog, IDC_INPUT_BUTTON_BASE + i), captureKey, 1, data))
                    throw std::runtime_error("Could not initialize the XInput binding field");
            }
            refresh(dialog, bindings);
            return TRUE;
        }
        if (message != WM_COMMAND && message != WM_TIMER)
            return FALSE;
        auto& settings = *reinterpret_cast<InputSettings*>(GetWindowLongPtrW(dialog, DWLP_USER));
        auto& bindings = settings.bindings;
        const auto port = player(dialog);
        auto& pad = bindings.pads[port];
        if (captureControllerButton(dialog, message, wparam, settings, pad.slot))
            return TRUE;
        if (message != WM_COMMAND)
            return FALSE;
        const auto id = LOWORD(wparam);
        const auto event = HIWORD(wparam);
        if (id == IDC_INPUT_DEFAULTS) {
            const auto defaults = defaultInputBindings();
            if (editingXInput(dialog)) {
                pad.buttons = defaults.pads[port].buttons;
                pad.slot = defaults.pads[port].slot;
            } else {
                pad.keys = defaults.pads[port].keys;
            }
            refresh(dialog, bindings);
        } else if (id == IDC_INPUT_SHORTCUTS && event == BN_CLICKED) {
            auto copy = bindings;
            InputSettings draft{copy};
            const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(dialog, GWLP_HINSTANCE));
            const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_XINPUT_SHORTCUTS), GetParent(dialog),
                shortcutSettingsProcedure, reinterpret_cast<LPARAM>(&draft));
            if (result == -1)
                throw std::runtime_error("Could not open the XInput shortcuts dialog");
            if (result == IDOK)
                bindings.shortcuts = copy.shortcuts;
        } else if ((id == IDC_INPUT_PLAYER || id == IDC_INPUT_SOURCE) && event == CBN_SELCHANGE) {
            refresh(dialog, bindings);
        } else if (id == IDC_INPUT_SLOT && event == CBN_SELCHANGE) {
            const auto slot = SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0);
            if (slot >= 0 && slot <= disabledXInput)
                pad.slot = static_cast<std::uint8_t>(slot);
            refresh(dialog, bindings);
        } else {
            return FALSE;
        }
        return TRUE;
    } catch (const std::exception& error) {
        MessageBoxA(dialog, error.what(), "Input settings", MB_OK | MB_ICONERROR);
        return FALSE;
    }
}

} // namespace

PROPSHEETPAGEW inputSettingsPage(HINSTANCE instance, InputSettings& settings)
{
    PROPSHEETPAGEW page{sizeof(PROPSHEETPAGEW)};
    page.dwFlags = PSP_USETITLE;
    page.hInstance = instance;
    page.pszTemplate = MAKEINTRESOURCEW(IDD_INPUT_SETTINGS);
    page.pszTitle = L"Input";
    page.pfnDlgProc = inputSettingsProcedure;
    page.lParam = reinterpret_cast<LPARAM>(&settings);
    return page;
}

} // namespace acemd::win32
