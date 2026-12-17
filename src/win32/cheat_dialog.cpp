#include "cheat_dialog.h"

#include "bios_settings.h"
#include "machine.h"
#include "save_ram.h"

#include <commctrl.h>
#include <commdlg.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>
#include <stdexcept>

namespace acemd::win32 {
namespace {

constexpr std::array widths{1u, 2u, 4u};
constexpr wchar_t jsonFilter[] = L"Cheat JSON (*.json)\0*.json\0";

std::wstring controlText(HWND dialog, int id)
{
    const auto control = GetDlgItem(dialog, id);
    std::wstring value(GetWindowTextLengthW(control) + 1, L'\0');
    value.resize(GetWindowTextW(control, value.data(), static_cast<int>(value.size())));
    return value;
}

std::optional<std::uint32_t> number(std::wstring_view input, int base = 10)
{
    const auto first = input.find_first_not_of(L" \t");
    if (first == std::wstring_view::npos)
        return std::nullopt;
    input = input.substr(first, input.find_last_not_of(L" \t") - first + 1);
    if (input.starts_with(L"0x") || input.starts_with(L"0X")) {
        input.remove_prefix(2);
        base = 16;
    } else if (input.starts_with(L'$')) {
        input.remove_prefix(1);
        base = 16;
    }
    std::array<char, 10> ascii;
    if (input.empty() || input.size() > ascii.size())
        return std::nullopt;
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] > 0x7f)
            return std::nullopt;
        ascii[i] = static_cast<char>(input[i]);
    }
    std::uint32_t value{};
    const auto end = ascii.data() + input.size();
    const auto [last, ec] = std::from_chars(ascii.data(), end, value, base);
    return last == end && ec == std::errc{} ? std::optional{value} : std::nullopt;
}

void fillCombo(HWND dialog, int id, std::initializer_list<const wchar_t*> options, unsigned selection)
{
    for (const auto option : options)
        SendDlgItemMessageW(dialog, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option));
    SendDlgItemMessageW(dialog, id, CB_SETCURSEL, selection, 0);
}

unsigned selectedWidth(HWND dialog, int id)
{
    const auto selected = SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0);
    return selected == CB_ERR ? 1 : widths[selected];
}

void status(HWND dialog, const wchar_t* text) { SetDlgItemTextW(dialog, IDC_CHEAT_STATUS, text); }

LRESULT CALLBACK closeOnF9(HWND control, UINT message, WPARAM key, LPARAM flags, UINT_PTR id, DWORD_PTR parent)
{
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(control, closeOnF9, id);
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && key == VK_F9) {
        if (!(flags & (LPARAM{1} << 30)))
            PostMessageW(reinterpret_cast<HWND>(parent), WM_COMMAND, IDCANCEL, 0);
        return 0;
    }
    return DefSubclassProc(control, message, key, flags);
}

BOOL CALLBACK installCloseKey(HWND control, LPARAM dialog)
{
    return SetWindowSubclass(control, closeOnF9, 1, dialog);
}

struct Session {
    HINSTANCE instance;
    Machine& machine;
    Storage& storage;
    std::string_view media;
    MemorySearch& search;
    std::vector<Cheat>& saved;
};

struct Editor {
    Session& session;
    std::vector<Cheat> draft;
    std::optional<Cheat> initial;
    int shown = LB_ERR;
    bool filling{}, dirty{};
};

int selectedCheat(HWND dialog)
{
    return static_cast<int>(SendDlgItemMessageW(dialog, IDC_CHEAT_LIST, LB_GETCURSEL, 0, 0));
}

void fillForm(HWND dialog, Editor& editor, const Cheat& cheat)
{
    editor.filling = true;
    SetDlgItemTextW(dialog, IDC_CHEAT_NAME, std::wstring(cheat.name.begin(), cheat.name.end()).c_str());
    const auto& patch = cheat.patch;
    SetDlgItemTextW(dialog, IDC_CHEAT_ADDRESS, patch.address ? std::format(L"{:06X}", patch.address).c_str() : L"");
    SetDlgItemTextW(dialog, IDC_CHEAT_VALUE, patch.address ? std::format(L"0x{:X}", patch.value).c_str() : L"");
    SendDlgItemMessageW(dialog, IDC_CHEAT_WIDTH, CB_SETCURSEL,
        std::ranges::find(widths, patch.width) - widths.begin(), 0);
    CheckDlgButton(dialog, IDC_CHEAT_ENABLED, cheat.enabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_CHEAT_ALWAYS, cheat.always ? BST_CHECKED : BST_UNCHECKED);
    editor.filling = editor.dirty = false;
}

void showDraft(HWND dialog, Editor& editor, int selected = LB_ERR)
{
    SendDlgItemMessageW(dialog, IDC_CHEAT_LIST, LB_RESETCONTENT, 0, 0);
    for (const auto& cheat : editor.draft) {
        const auto row = std::format(L"{} {}  {:06X}  {}  0x{:X}  {}", cheat.enabled ? L"[On]" : L"[Off]",
            std::wstring(cheat.name.begin(), cheat.name.end()), cheat.patch.address, cheat.patch.width, cheat.patch.value,
            cheat.always ? L"Every frame" : L"Once");
        if (SendDlgItemMessageW(dialog, IDC_CHEAT_LIST, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str())) < 0)
            throw std::runtime_error("Could not display cheat definitions");
    }
    SendDlgItemMessageW(dialog, IDC_CHEAT_LIST, LB_SETCURSEL, selected, 0);
    editor.shown = selected;
    fillForm(dialog, editor, selected == LB_ERR ? Cheat{} : editor.draft[selected]);
}

void exchange(HWND dialog, Editor& editor, bool exporting)
{
    auto& session = editor.session;
    if (exporting) {
        std::array<wchar_t, 32768> path{};
        lstrcpyW(path.data(), L"cheats.json");
        OPENFILENAMEW picker{sizeof(OPENFILENAMEW)};
        picker.hwndOwner = dialog;
        picker.lpstrFilter = jsonFilter;
        picker.lpstrFile = path.data();
        picker.nMaxFile = static_cast<DWORD>(path.size());
        picker.lpstrDefExt = L"json";
        picker.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetSaveFileNameW(&picker)) {
            const auto document = session.storage.cheatDocument(session.media, session.saved, true);
            replaceSaveRam(path.data(), {reinterpret_cast<const std::uint8_t*>(document.data()), document.size()}, "cheat JSON");
            status(dialog, L"Saved cheats exported.");
        } else if (CommDlgExtendedError()) {
            throw std::runtime_error("Could not open the export file picker");
        }
        return;
    }

    const auto path = chooseImageFile(dialog, jsonFilter);
    if (!path)
        return;
    const auto size = std::filesystem::file_size(*path);
    if (!size || size > maxCheatDocumentBytes)
        throw std::runtime_error("Cheat JSON must be between 1 byte and 1 MiB");
    std::string document(static_cast<std::size_t>(size), '\0');
    loadSaveRam(*path, {reinterpret_cast<std::uint8_t*>(document.data()), document.size()}, "cheat JSON");
    auto imported = session.storage.parseCheatDocument(session.media, document);
    if (!imported)
        throw std::runtime_error("Invalid cheat JSON or a different game");
    auto merged = editor.draft;
    for (auto& cheat : *imported) {
        if (std::ranges::any_of(merged, [&](const auto& other) { return other.patch == cheat.patch && other.always == cheat.always; }))
            continue;
        cheat.enabled = false;
        merged.push_back(std::move(cheat));
    }
    if (merged.size() > maxCheats)
        throw std::runtime_error("The cheat list would exceed 256 entries");
    editor.draft = std::move(merged);
    showDraft(dialog, editor);
    status(dialog, L"New cheats are disabled. Choose Apply Changes to keep them.");
}

INT_PTR CALLBACK editCheats(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    try {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(dialog, DWLP_USER, lparam);
            auto& editor = *reinterpret_cast<Editor*>(lparam);
            fillCombo(dialog, IDC_CHEAT_WIDTH, {L"Byte", L"Word", L"Long"}, 0);
            SendDlgItemMessageW(dialog, IDC_CHEAT_NAME, EM_SETLIMITTEXT, maxCheatName, 0);
            SendDlgItemMessageW(dialog, IDC_CHEAT_ADDRESS, EM_SETLIMITTEXT, 12, 0);
            SendDlgItemMessageW(dialog, IDC_CHEAT_VALUE, EM_SETLIMITTEXT, 12, 0);
            showDraft(dialog, editor);
            if (editor.initial)
                fillForm(dialog, editor, *editor.initial);
            EnumChildWindows(dialog, installCloseKey, reinterpret_cast<LPARAM>(dialog));
            status(dialog, L"Add or update an entry, then choose Apply Changes.");
            return TRUE;
        }
        if (message != WM_COMMAND && message != WM_CLOSE)
            return FALSE;
        const auto pointer = GetWindowLongPtrW(dialog, DWLP_USER);
        if (!pointer)
            return FALSE;
        auto& editor = *reinterpret_cast<Editor*>(pointer);
        const auto id = message == WM_CLOSE ? IDCANCEL : LOWORD(wparam);
        const auto event = HIWORD(wparam);
        const auto selected = selectedCheat(dialog);
        switch (id) {
        case IDCANCEL:
            if ((!editor.dirty && editor.draft == editor.session.saved) || MessageBoxW(dialog,
                L"Discard unsaved changes to the cheat list?", L"Cheat Editor", MB_YESNO | MB_ICONQUESTION) == IDYES)
                EndDialog(dialog, IDCANCEL);
            return TRUE;
        case IDC_CHEAT_LIST:
            if (event == LBN_SELCHANGE && selected != LB_ERR && selected != editor.shown) {
                if (editor.dirty && MessageBoxW(dialog, L"Discard changes to the current entry?", L"Cheat Editor",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) {
                    SendDlgItemMessageW(dialog, IDC_CHEAT_LIST, LB_SETCURSEL, editor.shown, 0);
                } else {
                    editor.shown = selected;
                    fillForm(dialog, editor, editor.draft[selected]);
                }
            }
            return TRUE;
        case IDC_CHEAT_ADD: case IDC_CHEAT_UPDATE: {
            if (id == IDC_CHEAT_UPDATE && selected == LB_ERR) {
                status(dialog, L"Select an entry to update.");
                return TRUE;
            }
            const auto name = controlText(dialog, IDC_CHEAT_NAME);
            const auto address = number(controlText(dialog, IDC_CHEAT_ADDRESS), 16);
            const auto value = number(controlText(dialog, IDC_CHEAT_VALUE));
            Cheat cheat{{name.begin(), name.end()}, {address.value_or(0), selectedWidth(dialog, IDC_CHEAT_WIDTH), value.value_or(0)},
                IsDlgButtonChecked(dialog, IDC_CHEAT_ENABLED) == BST_CHECKED,
                IsDlgButtonChecked(dialog, IDC_CHEAT_ALWAYS) == BST_CHECKED};
            if (!address || !value || !validCheat(cheat)) {
                status(dialog, L"Enter a name, an FF0000-FFFFFF address and a value that fits.");
                return TRUE;
            }
            if (id == IDC_CHEAT_ADD && editor.draft.size() >= maxCheats) {
                status(dialog, L"The cheat list has reached its 256-entry limit.");
                return TRUE;
            }
            const auto index = id == IDC_CHEAT_ADD ? static_cast<int>(editor.draft.size()) : selected;
            if (id == IDC_CHEAT_ADD)
                editor.draft.push_back(std::move(cheat));
            else
                editor.draft[index] = std::move(cheat);
            showDraft(dialog, editor, index);
            status(dialog, L"Choose Apply Changes to keep your changes.");
            return TRUE;
        }
        case IDC_CHEAT_REMOVE:
            if (selected != LB_ERR) {
                editor.draft.erase(editor.draft.begin() + selected);
                showDraft(dialog, editor);
                status(dialog, L"Choose Apply Changes to keep your changes.");
            }
            return TRUE;
        case IDC_CHEAT_APPLY:
            if (editor.dirty || selected == LB_ERR || !editor.draft[selected].enabled || editor.draft[selected].always) {
                status(dialog, L"Select an enabled single-use cheat after adding or updating it.");
            } else {
                editor.session.machine.applyWorkRamPatch(editor.draft[selected].patch);
                editor.session.search.refresh(editor.session.machine.workRam());
                status(dialog, L"Cheat applied once.");
            }
            return TRUE;
        case IDC_CHEAT_SAVE:
            if (editor.dirty) {
                status(dialog, L"Add or update the current entry before applying changes.");
            } else {
                editor.session.saved = editor.draft;
                status(dialog, L"Changes accepted. Cheats are saved when the game closes.");
            }
            return TRUE;
        case IDC_CHEAT_IMPORT: case IDC_CHEAT_EXPORT:
            if (id == IDC_CHEAT_IMPORT && editor.dirty) {
                status(dialog, L"Add or update the current entry before importing.");
            } else {
                exchange(dialog, editor, id == IDC_CHEAT_EXPORT);
            }
            return TRUE;
        case IDC_CHEAT_NAME: case IDC_CHEAT_ADDRESS: case IDC_CHEAT_VALUE: case IDC_CHEAT_WIDTH:
        case IDC_CHEAT_ENABLED: case IDC_CHEAT_ALWAYS:
            if (!editor.filling && (event == EN_CHANGE || event == CBN_SELCHANGE || event == BN_CLICKED))
                editor.dirty = true;
            return TRUE;
        default:
            return FALSE;
        }
    } catch (const std::exception& error) {
        MessageBoxA(dialog, error.what(), "Cheat Editor", MB_OK | MB_ICONERROR);
        return TRUE;
    }
}

void openEditor(HWND owner, Session& session, std::optional<Cheat> initial = {})
{
    Editor editor{session, session.saved, std::move(initial)};
    if (DialogBoxParamW(session.instance, MAKEINTRESOURCEW(IDD_CHEAT_EDITOR), owner, editCheats,
            reinterpret_cast<LPARAM>(&editor)) == -1)
        throw std::runtime_error("Could not open the cheat editor");
}

void showResults(HWND dialog, const MemorySearch& search)
{
    const auto list = GetDlgItem(dialog, IDC_SEARCH_RESULTS);
    ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCount(list, static_cast<int>(search.size()));
    InvalidateRect(list, nullptr, FALSE);
    status(dialog, std::format(L"{} {}. Double-click a result to define a cheat.", search.size(),
        search.size() == 1 ? L"address" : L"addresses").c_str());
}

INT_PTR CALLBACK searchMemory(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    try {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(dialog, DWLP_USER, lparam);
            auto& session = *reinterpret_cast<Session*>(lparam);
            session.search.capture(session.machine.workRam());
            fillCombo(dialog, IDC_SEARCH_WIDTH, {L"Byte", L"Word", L"Long"},
                static_cast<unsigned>(std::ranges::find(widths, session.search.width()) - widths.begin()));
            fillCombo(dialog, IDC_SEARCH_CONDITION, {L"Equal", L"Unchanged", L"Changed", L"Increased", L"Decreased"}, 0);
            SetDlgItemTextW(dialog, IDC_SEARCH_VALUE, L"0");
            const auto list = GetDlgItem(dialog, IDC_SEARCH_RESULTS);
            RECT bounds{};
            GetClientRect(list, &bounds);
            ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT);
            wchar_t* const headings[]{const_cast<wchar_t*>(L"Address"), const_cast<wchar_t*>(L"Current"), const_cast<wchar_t*>(L"Previous")};
            for (unsigned i = 0; i < std::size(headings); ++i) {
                LVCOLUMNW column{LVCF_TEXT | LVCF_WIDTH};
                column.pszText = headings[i];
                column.cx = (bounds.right - GetSystemMetrics(SM_CXVSCROLL)) / 3;
                ListView_InsertColumn(list, i, &column);
            }
            EnumChildWindows(dialog, installCloseKey, reinterpret_cast<LPARAM>(dialog));
            showResults(dialog, session.search);
            return TRUE;
        }
        if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        if (message != WM_NOTIFY && message != WM_COMMAND)
            return FALSE;
        const auto pointer = GetWindowLongPtrW(dialog, DWLP_USER);
        if (!pointer)
            return FALSE;
        auto& session = *reinterpret_cast<Session*>(pointer);
        auto& search = session.search;
        if (message == WM_NOTIFY) {
            const auto& header = *reinterpret_cast<const NMHDR*>(lparam);
            if (header.idFrom != IDC_SEARCH_RESULTS)
                return FALSE;
            if (header.code == LVN_GETDISPINFOW) {
                auto& item = reinterpret_cast<NMLVDISPINFOW*>(lparam)->item;
                if ((item.mask & LVIF_TEXT) && item.iItem >= 0 && static_cast<std::size_t>(item.iItem) < search.size()) {
                    const auto result = search.result(item.iItem);
                    const auto text = item.iSubItem == 0 ? std::format(L"{:06X}", result.address)
                        : item.iSubItem == 1 ? std::format(L"0x{:X}", result.current)
                        : result.previous ? std::format(L"0x{:X}", *result.previous) : L"";
                    lstrcpynW(item.pszText, text.c_str(), item.cchTextMax);
                }
            } else if (header.code == NM_DBLCLK) {
                const auto index = reinterpret_cast<const NMITEMACTIVATE*>(lparam)->iItem;
                if (index >= 0 && static_cast<std::size_t>(index) < search.size()) {
                    const auto result = search.result(index);
                    openEditor(dialog, session, Cheat{{}, {result.address, search.width(), result.current}});
                    showResults(dialog, search);
                }
            }
            return TRUE;
        }
        const auto id = LOWORD(wparam);
        if (id == IDC_SEARCH_RESET || (id == IDC_SEARCH_WIDTH && HIWORD(wparam) == CBN_SELCHANGE)) {
            search.reset(selectedWidth(dialog, IDC_SEARCH_WIDTH));
            showResults(dialog, search);
        } else if (id == IDC_SEARCH_FILTER) {
            const auto selected = SendDlgItemMessageW(dialog, IDC_SEARCH_CONDITION, CB_GETCURSEL, 0, 0);
            const auto condition = static_cast<SearchCondition>(selected);
            const auto value = condition == SearchCondition::equal ? number(controlText(dialog, IDC_SEARCH_VALUE)) : std::optional{0u};
            if (!value || !search.filter(condition, *value)) {
                status(dialog, condition == SearchCondition::equal ? L"Enter a value that fits the selected width."
                    : L"Close the search, advance the game, and open F9 again to compare.");
            } else {
                showResults(dialog, search);
            }
        } else if (id == IDC_SEARCH_CONDITION && HIWORD(wparam) == CBN_SELCHANGE) {
            EnableWindow(GetDlgItem(dialog, IDC_SEARCH_VALUE), SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0) == 0);
        } else if (id == IDC_SEARCH_EDITOR) {
            openEditor(dialog, session);
            showResults(dialog, search);
        } else {
            return FALSE;
        }
        return TRUE;
    } catch (const std::exception& error) {
        MessageBoxA(dialog, error.what(), "Memory Search", MB_OK | MB_ICONERROR);
        return TRUE;
    }
}

} // namespace

void showCheatDialog(HWND owner, HINSTANCE instance, Machine& machine, Storage& storage,
    std::string_view media, MemorySearch& search, std::vector<Cheat>& saved, bool editor)
{
    const INITCOMMONCONTROLSEX controls{sizeof(INITCOMMONCONTROLSEX), ICC_LISTVIEW_CLASSES};
    if (!InitCommonControlsEx(&controls))
        throw std::runtime_error("Could not initialize the memory search controls");
    Session session{instance, machine, storage, media, search, saved};
    if (editor)
        openEditor(owner, session);
    else if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MEMORY_SEARCH), owner, searchMemory,
            reinterpret_cast<LPARAM>(&session)) == -1)
        throw std::runtime_error("Could not open the memory search");
}

} // namespace acemd::win32
