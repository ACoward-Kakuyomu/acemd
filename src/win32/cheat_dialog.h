#pragma once

#define IDD_MEMORY_SEARCH 350
#define IDC_SEARCH_WIDTH 351
#define IDC_SEARCH_CONDITION 352
#define IDC_SEARCH_VALUE 353
#define IDC_SEARCH_FILTER 354
#define IDC_SEARCH_RESET 355
#define IDC_SEARCH_RESULTS 356
#define IDC_SEARCH_EDITOR 357
#define IDC_CHEAT_STATUS 358
#define IDD_CHEAT_EDITOR 360
#define IDC_CHEAT_LIST 361
#define IDC_CHEAT_NAME 362
#define IDC_CHEAT_ADDRESS 363
#define IDC_CHEAT_WIDTH 364
#define IDC_CHEAT_VALUE 365
#define IDC_CHEAT_ENABLED 366
#define IDC_CHEAT_ALWAYS 367
#define IDC_CHEAT_ADD 368
#define IDC_CHEAT_UPDATE 369
#define IDC_CHEAT_REMOVE 370
#define IDC_CHEAT_APPLY 371
#define IDC_CHEAT_SAVE 372
#define IDC_CHEAT_IMPORT 373
#define IDC_CHEAT_EXPORT 374

#ifndef RC_INVOKED
#include "storage.h"

#include <windows.h>

namespace acemd {
class Machine;

namespace win32 {

void showCheatDialog(HWND owner, HINSTANCE instance, Machine& machine, Storage& storage,
    std::string_view media, MemorySearch& search, std::vector<Cheat>& saved, bool editor);

} // namespace win32
} // namespace acemd
#endif
