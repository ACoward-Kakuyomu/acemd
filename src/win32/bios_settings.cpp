#include "bios_settings.h"
#include "input_settings.h"
#include "media_identity.h"

#include <commdlg.h>
#include <commctrl.h>

#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace acemd::win32 {
namespace {

std::wstring describe(const BiosRegistration& entry)
{
    auto text = entry.path.filename().wstring();
    if (!entry.title.empty())
        text += L" \u2014 " + std::wstring(entry.title.begin(), entry.title.end());
    return text;
}

struct BiosSettings {
    std::vector<BiosRegistration> entries;
    InputBindings bindings;

    void updateSelection(HWND dialog, int selected) const
    {
        const bool hasSelection = selected != LB_ERR;
        SetDlgItemTextW(dialog, IDC_BIOS_PATH, hasSelection ? entries[selected].path.c_str() : L"");
        EnableWindow(GetDlgItem(dialog, IDC_BIOS_REMOVE), hasSelection);
        EnableWindow(GetDlgItem(dialog, IDC_BIOS_UP), hasSelection && selected > 0);
        EnableWindow(GetDlgItem(dialog, IDC_BIOS_DOWN), hasSelection && selected + 1 < static_cast<int>(entries.size()));
    }

    void refresh(HWND dialog, int selected) const
    {
        const auto list = GetDlgItem(dialog, IDC_BIOS_LIST);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            const auto row = std::to_wstring(i + 1) + L". [" + regionName(entry.region) + L"] " + describe(entry);
            if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str())) < 0)
                throw std::runtime_error("Could not fill the BIOS list");
        }
        SendMessageW(list, LB_SETCURSEL, selected, 0);
        updateSelection(dialog, selected);
    }

    void add(HWND dialog)
    {
        const auto selected = chooseImageFile(dialog, biosFileFilter);
        if (!selected)
            return;
        const auto path = std::filesystem::absolute(*selected).lexically_normal();
        const auto duplicate = [&](const BiosRegistration& entry) {
            const auto message = L"This BIOS is already registered.\n\n" + describe(entry)
                + L"\n" + entry.path.wstring();
            MessageBoxW(dialog, message.c_str(), L"Mega CD BIOS", MB_OK | MB_ICONWARNING);
        };
        for (const auto& entry : entries) {
            if (CompareStringOrdinal(entry.path.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL) {
                duplicate(entry);
                return;
            }
        }

        auto bios = inspectBios(path);
        const auto& registration = bios.registration;
        std::wstring matches;
        for (const auto& entry : entries) {
            if (entry.digests == registration.digests) {
                duplicate(entry);
                return;
            }
            if (entry.region == registration.region)
                matches += L"\n\n" + describe(entry) + L"\n" + entry.path.wstring();
        }
        if (!matches.empty()) {
            const auto message = std::wstring(regionName(registration.region))
                + L" BIOS already in the list. The new BIOS will be added at the end." + matches;
            MessageBoxW(dialog, message.c_str(), L"Mega CD BIOS", MB_OK | MB_ICONINFORMATION);
        }
        entries.push_back(std::move(bios.registration));
        refresh(dialog, static_cast<int>(entries.size()) - 1);
    }
};

INT_PTR CALLBACK biosSettingsProcedure(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    try {
        if (message == WM_INITDIALOG) {
            const auto data = reinterpret_cast<const PROPSHEETPAGEW*>(lparam)->lParam;
            SetWindowLongPtrW(dialog, DWLP_USER, data);
            auto& settings = *reinterpret_cast<BiosSettings*>(data);
            settings.refresh(dialog, settings.entries.empty() ? LB_ERR : 0);
            return TRUE;
        }
        if (message != WM_COMMAND && message != WM_NOTIFY)
            return FALSE;
        auto& settings = *reinterpret_cast<BiosSettings*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (message == WM_NOTIFY && reinterpret_cast<const NMHDR*>(lparam)->code == PSN_APPLY) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, PSNRET_NOERROR);
            return TRUE;
        }
        if (message != WM_COMMAND)
            return FALSE;
        auto& entries = settings.entries;
        const auto selected = static_cast<int>(SendDlgItemMessageW(dialog, IDC_BIOS_LIST, LB_GETCURSEL, 0, 0));
        switch (LOWORD(wparam)) {
        case IDC_BIOS_LIST: settings.updateSelection(dialog, selected); break;
        case IDC_BIOS_ADD: settings.add(dialog); break;
        case IDC_BIOS_REMOVE:
            if (selected != LB_ERR) {
                entries.erase(entries.begin() + selected);
                settings.refresh(dialog, std::min(selected, static_cast<int>(entries.size()) - 1));
            }
            break;
        case IDC_BIOS_UP: case IDC_BIOS_DOWN: {
            const auto destination = selected + (LOWORD(wparam) == IDC_BIOS_UP ? -1 : 1);
            if (selected != LB_ERR && destination >= 0 && destination < static_cast<int>(entries.size())) {
                std::swap(entries[selected], entries[destination]);
                settings.refresh(dialog, destination);
            }
            break;
        }
        default: return FALSE;
        }
    } catch (const std::exception& error) {
        MessageBoxA(dialog, error.what(), "Settings", MB_OK | MB_ICONERROR);
        if (message == WM_NOTIFY)
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, PSNRET_INVALID_NOCHANGEPAGE);
    }
    return TRUE;
}

} // namespace

RegisteredBios inspectBios(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (input.tellg() != CdBios::size)
        throw std::runtime_error("Could not open BIOS, or file is not a raw 128 KiB image");
    Bytes bytes(CdBios::size);
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
        throw std::runtime_error("Could not read the complete BIOS");
    if (regionMask(std::span<const std::uint8_t>(bytes).subspan<regionFieldOffset, regionFieldSize>()) == 0)
        throw std::runtime_error("The BIOS header does not declare a region");
    std::string title;
    for (const auto byte : std::span(bytes).subspan<0x120, 48>())
        title.push_back(byte >= 0x20 && byte <= 0x7e ? static_cast<char>(byte) : ' ');
    const auto last = title.find_last_not_of(' ');
    title.resize(last == std::string::npos ? 0 : last + 1);
    auto digests = biosDigests(bytes);
    auto image = CdBios::fromBytes(std::move(bytes));
    const auto region = image.region();
    return {std::move(image), {path, region, std::move(title), std::move(digests)}};
}

const wchar_t* regionName(Region region) noexcept
{
    switch (region) {
    case Region::japan: return L"Japan";
    case Region::northAmerica: return L"North America";
    case Region::europe: return L"Europe";
    case Region::japanPal: return L"Japan (PAL)";
    }
    return L"Unknown";
}

std::optional<std::filesystem::path> chooseImageFile(HWND owner, const wchar_t* filter)
{
    std::array<wchar_t, 32768> path{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrFilter = filter;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&dialog))
        return std::filesystem::path(path.data());
    if (CommDlgExtendedError() != 0)
        throw std::runtime_error("Could not open the file selection dialog");
    return std::nullopt;
}

bool showSettings(HWND owner, HINSTANCE instance, std::vector<BiosRegistration>& entries, InputBindings& bindings,
    AnalogSettings& analogSettings)
{
    BiosSettings settings{entries, bindings};
    const INITCOMMONCONTROLSEX controls{sizeof(INITCOMMONCONTROLSEX), ICC_TAB_CLASSES};
    if (!InitCommonControlsEx(&controls))
        throw std::runtime_error("Could not initialize the settings tabs");
    PROPSHEETPAGEW bios{sizeof(PROPSHEETPAGEW)};
    bios.dwFlags = PSP_USETITLE;
    bios.hInstance = instance;
    bios.pszTemplate = MAKEINTRESOURCEW(IDD_BIOS_SETTINGS);
    bios.pszTitle = L"Mega CD BIOS";
    bios.pfnDlgProc = biosSettingsProcedure;
    bios.lParam = reinterpret_cast<LPARAM>(&settings);
    PROPSHEETPAGEW audio{sizeof(PROPSHEETPAGEW)};
    audio.dwFlags = PSP_USETITLE;
    audio.hInstance = instance;
    audio.pszTemplate = MAKEINTRESOURCEW(IDD_AUDIO_SETTINGS);
    audio.pszTitle = L"Audio";
    audio.pfnDlgProc = [](HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) -> INT_PTR {
        const auto add = [dialog](int control, const wchar_t* label, auto value, auto selected) {
            const auto item = SendDlgItemMessageW(dialog, control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
            if (item < 0)
                return;
            SendDlgItemMessageW(dialog, control, CB_SETITEMDATA, item, static_cast<LPARAM>(value));
            if (value == selected)
                SendDlgItemMessageW(dialog, control, CB_SETCURSEL, item, 0);
        };
        const auto read = [dialog](int control, auto& value) {
            const auto item = SendDlgItemMessageW(dialog, control, CB_GETCURSEL, 0, 0);
            if (item != CB_ERR)
                value = static_cast<std::remove_reference_t<decltype(value)>>(
                    SendDlgItemMessageW(dialog, control, CB_GETITEMDATA, item, 0));
        };
        const auto fillOutputs = [&](AnalogSettings settings) {
            constexpr std::array labels{L"Mega Drive stereo", L"Mega CD RCA (expansion port)", L"Mega CD RCA (mixing cable)"};
            settings.output = resolveAnalogOutput(settings);
            const auto available = availableAnalogOutputs(settings);
            SendDlgItemMessageW(dialog, IDC_ANALOG_OUTPUT, CB_RESETCONTENT, 0, 0);
            for (unsigned i = 0; i < labels.size(); ++i) {
                if (available[i])
                    add(IDC_ANALOG_OUTPUT, labels[i], static_cast<AnalogOutput>(i), settings.output);
            }
            EnableWindow(GetDlgItem(dialog, IDC_ANALOG_OUTPUT), available[1] || available[2]);
        };
        if (message == WM_INITDIALOG) {
            const auto parameter = reinterpret_cast<const PROPSHEETPAGEW*>(lparam)->lParam;
            SetWindowLongPtrW(dialog, DWLP_USER, parameter);
            const auto& settings = *reinterpret_cast<const AnalogSettings*>(parameter);
            using Profile = AnalogProfile;
            for (const auto& [profile, label] : std::initializer_list<std::pair<Profile, const wchar_t*>>{
                    {Profile::legacy, L"Filter off"},
                    {Profile::md1Early, L"MD1 early headphones (approx.)"},
                    {Profile::md1Late, L"MD1 late headphones (approx.)"},
                    {Profile::md1Va4, L"MD1 VA4 headphones (experimental)"},
                    {Profile::md2Early, L"MD2 early stereo (experimental)"},
                    {Profile::md2Va3, L"MD2 VA3 stereo (experimental)"}})
                add(IDC_ANALOG_PROFILE, label, profile, settings.md);
            for (const auto& [profile, label] : std::initializer_list<std::pair<Profile, const wchar_t*>>{
                    {Profile::legacy, L"Filter off"},
                    {Profile::mcd1Pcm, L"Mega CD 1 PCM filter (experimental)"},
                    {Profile::mcd2Sources, L"Mega CD 2 PCM / CD-DA (experimental)"}})
                add(IDC_CD_ANALOG_PROFILE, label, profile, settings.cd);
            fillOutputs(settings);
            return TRUE;
        }
        if (message == WM_COMMAND && HIWORD(wparam) == CBN_SELCHANGE
            && (LOWORD(wparam) == IDC_ANALOG_PROFILE || LOWORD(wparam) == IDC_CD_ANALOG_PROFILE)) {
            AnalogSettings settings;
            read(IDC_ANALOG_PROFILE, settings.md);
            read(IDC_CD_ANALOG_PROFILE, settings.cd);
            read(IDC_ANALOG_OUTPUT, settings.output);
            fillOutputs(settings);
            return TRUE;
        }
        if (message == WM_NOTIFY && reinterpret_cast<const NMHDR*>(lparam)->code == PSN_APPLY) {
            auto& settings = *reinterpret_cast<AnalogSettings*>(GetWindowLongPtrW(dialog, DWLP_USER));
            read(IDC_ANALOG_PROFILE, settings.md);
            read(IDC_CD_ANALOG_PROFILE, settings.cd);
            read(IDC_ANALOG_OUTPUT, settings.output);
            settings.output = resolveAnalogOutput(settings);
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, PSNRET_NOERROR);
            return TRUE;
        }
        return FALSE;
    };
    audio.lParam = reinterpret_cast<LPARAM>(&analogSettings);
    InputSettings input{settings.bindings};
    const std::array pages{bios, inputSettingsPage(instance, input), audio};
    PROPSHEETHEADERW sheet{sizeof(PROPSHEETHEADERW)};
    sheet.dwFlags = PSH_PROPSHEETPAGE | PSH_NOAPPLYNOW | PSH_NOCONTEXTHELP;
    sheet.hwndParent = owner;
    sheet.hInstance = instance;
    sheet.pszCaption = L"Settings";
    sheet.nPages = static_cast<UINT>(pages.size());
    sheet.ppsp = pages.data();
    const auto result = PropertySheetW(&sheet);
    if (result == -1)
        throw std::runtime_error("Could not open the settings dialog");
    if (result > 0) {
        entries = std::move(settings.entries);
        bindings = settings.bindings;
    }
    return result > 0;
}

} // namespace acemd::win32
