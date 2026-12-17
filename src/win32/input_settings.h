#pragma once

#define IDD_INPUT_SETTINGS 240
#define IDC_INPUT_PLAYER 241
#define IDC_INPUT_SLOT 242
#define IDC_INPUT_DEFAULTS 243
#define IDC_INPUT_STATUS 244
#define IDC_INPUT_SOURCE 245
#define IDC_INPUT_SLOT_LABEL 246
#define IDC_INPUT_HELP 247
#define IDC_INPUT_SHORTCUTS 248
#define IDC_INPUT_SHORTCUT_CONFLICT 249
#define IDC_INPUT_LABEL_BASE 250
#define IDC_INPUT_KEY_BASE 270
#define IDC_INPUT_BUTTON_BASE 290
#define IDC_INPUT_BUTTON_LABEL_BASE 310
#define IDD_XINPUT_SHORTCUTS 329
#define IDC_INPUT_SHORTCUT_BASE 330

#ifndef RC_INVOKED
#include "input_bindings.h"
#include <prsht.h>

namespace acemd::win32 {

struct InputSettings {
    InputBindings& bindings;
    XInputButtonCapture capture;
};

PROPSHEETPAGEW inputSettingsPage(HINSTANCE instance, InputSettings& settings);

} // namespace acemd::win32
#endif
