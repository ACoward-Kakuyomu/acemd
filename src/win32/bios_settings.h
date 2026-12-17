#pragma once

#define IDD_BIOS_SETTINGS 210
#define IDC_BIOS_LIST 211
#define IDC_BIOS_ADD 212
#define IDC_BIOS_REMOVE 213
#define IDC_BIOS_UP 214
#define IDC_BIOS_DOWN 215
#define IDC_BIOS_PATH 216
#define IDD_AUDIO_SETTINGS 217
#define IDC_ANALOG_PROFILE 218
#define IDC_CD_ANALOG_PROFILE 219
#define IDC_ANALOG_OUTPUT 220

#ifndef RC_INVOKED
#include "mega_cd.h"
#include "storage.h"
#include "input_bindings.h"

#include <windows.h>

namespace acemd::win32 {

inline constexpr wchar_t biosFileFilter[] = L"Mega CD BIOS (*.bin;*.rom)\0*.bin;*.rom\0All files\0*.*\0";

struct RegisteredBios {
    CdBios image;
    BiosRegistration registration;
};

RegisteredBios inspectBios(const std::filesystem::path& path);
const wchar_t* regionName(Region region) noexcept;
std::optional<std::filesystem::path> chooseImageFile(HWND owner, const wchar_t* filter);
bool showSettings(HWND owner, HINSTANCE instance, std::vector<BiosRegistration>& entries, InputBindings& bindings,
    AnalogSettings& analogSettings);

} // namespace acemd::win32
#endif
