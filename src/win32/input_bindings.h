#pragma once

#include "pad.h"

#include <windows.h>
#include <Xinput.h>

#include <array>
#include <bitset>
#include <optional>
#include <span>

namespace acemd::win32 {

struct PadControl {
    PadButton button;
    const wchar_t* name;
};

inline constexpr PadControl padControls[]{
    {PadButton::up, L"Up"}, {PadButton::down, L"Down"},
    {PadButton::left, L"Left"}, {PadButton::right, L"Right"},
    {PadButton::a, L"A"}, {PadButton::b, L"B"}, {PadButton::c, L"C"},
    {PadButton::x, L"X"}, {PadButton::y, L"Y"}, {PadButton::z, L"Z"},
    {PadButton::start, L"Start"}, {PadButton::mode, L"Mode"}
};

inline constexpr unsigned disabledXInput = XUSER_MAX_COUNT;
inline constexpr unsigned firstActionControl = 4;
inline constexpr std::uint32_t xinputLeftTrigger = 1u << 24;
inline constexpr std::uint32_t xinputRightTrigger = 1u << 25;
inline constexpr std::uint32_t reservedStickPresses = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;

using KeyboardKey = std::uint16_t;
inline constexpr KeyboardKey keypadEnter = 0x100;
using HeldKeys = std::bitset<keypadEnter + 1>;

struct PadBindings {
    std::array<KeyboardKey, std::size(padControls)> keys{};
    std::array<std::uint32_t, std::size(padControls) - firstActionControl> buttons{};
    std::uint8_t slot{};
    bool operator==(const PadBindings&) const = default;
};
enum class XInputAction { fastForward, fullscreen, save, load, previousSlot, nextSlot };
inline constexpr std::array stateShortcutActions{XInputAction::save, XInputAction::load,
    XInputAction::previousSlot, XInputAction::nextSlot};
using StateShortcutBindings = std::array<std::uint32_t, stateShortcutActions.size()>;

struct InputBindings {
    std::array<PadBindings, 2> pads;
    StateShortcutBindings shortcuts;
    bool operator==(const InputBindings&) const = default;
};

struct XInputShortcutSample {
    std::uint32_t gamepad;
    std::optional<XInputAction> action;
};

class XInputShortcuts {
public:
    void suspend() noexcept { ready_ = false; }
    XInputShortcutSample update(const StateShortcutBindings& bindings, std::uint32_t inputs, bool active) noexcept;

private:
    std::uint32_t previous_{};
    std::uint32_t consumed_{};
    bool ready_{};
};

struct XInputChoice {
    std::uint32_t mask;
    const wchar_t* name;
};

std::span<const XInputChoice> xinputChoices() noexcept;
class XInputButtonCapture {
public:
    void begin(std::uint32_t held) noexcept { held_ = held; }
    std::uint32_t update(std::uint32_t held) noexcept;

private:
    std::uint32_t held_{};
};

InputBindings defaultInputBindings() noexcept;
bool assignableKey(unsigned key) noexcept;
KeyboardKey keyboardKey(WPARAM key, LPARAM flags) noexcept;

// Format 3 appends the 1P state shortcuts to the format 2 pad settings.
inline constexpr std::size_t padBindingsSize = 1 + 2 * (1 + std::size(padControls) * 2
    + (std::size(padControls) - firstActionControl) * 4);
inline constexpr std::size_t inputBindingsSize = padBindingsSize + sizeof(std::uint32_t) * stateShortcutActions.size();
std::array<std::uint8_t, inputBindingsSize> encodeInputBindings(const InputBindings& bindings) noexcept;
std::optional<InputBindings> decodeInputBindings(std::span<const std::uint8_t> bytes) noexcept;

std::uint32_t gamepadInputs(const XINPUT_GAMEPAD& raw) noexcept;
std::uint32_t pollXInput(unsigned slot) noexcept;
std::uint16_t mappedButtons(const PadBindings& bindings, const HeldKeys& keys,
    std::uint32_t gamepad) noexcept;

} // namespace acemd::win32
