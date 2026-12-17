// XInput stick deadzones follow acesms (see docs/REUSE.md).
#include "input_bindings.h"

#include <algorithm>

namespace acemd::win32 {
namespace {

constexpr auto stickLeftUp = 1u << 16, stickLeftDown = 1u << 17;
constexpr auto stickLeftLeft = 1u << 18, stickLeftRight = 1u << 19;
constexpr auto rightStickTilt = 1u << 26;
constexpr std::array fixedDirections{
    XINPUT_GAMEPAD_DPAD_UP | stickLeftUp, XINPUT_GAMEPAD_DPAD_DOWN | stickLeftDown,
    XINPUT_GAMEPAD_DPAD_LEFT | stickLeftLeft, XINPUT_GAMEPAD_DPAD_RIGHT | stickLeftRight
};
constexpr std::size_t legacyBindingsSize = 1 + 2 * (1 + std::size(padControls) * 5);

constexpr XInputChoice choices[]{
    {0, L"(Unassigned)"},
    {XINPUT_GAMEPAD_A, L"A"}, {XINPUT_GAMEPAD_B, L"B"},
    {XINPUT_GAMEPAD_X, L"X"}, {XINPUT_GAMEPAD_Y, L"Y"},
    {XINPUT_GAMEPAD_LEFT_SHOULDER, L"Left shoulder"}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, L"Right shoulder"},
    {xinputLeftTrigger, L"Left trigger"}, {xinputRightTrigger, L"Right trigger"},
    {XINPUT_GAMEPAD_START, L"Start"}, {XINPUT_GAMEPAD_BACK, L"Back"},
    {XINPUT_GAMEPAD_LEFT_THUMB, L"Left stick press"}, {XINPUT_GAMEPAD_RIGHT_THUMB, L"Right stick press"}
};

} // namespace

std::span<const XInputChoice> xinputChoices() noexcept
{
    return choices;
}

std::uint32_t XInputButtonCapture::update(std::uint32_t held) noexcept
{
    const auto pressed = held & ~held_;
    held_ = held;
    for (const auto& choice : choices) {
        if (pressed & choice.mask)
            return choice.mask;
    }
    return 0;
}

XInputShortcutSample XInputShortcuts::update(const StateShortcutBindings& bindings, std::uint32_t inputs, bool active) noexcept
{
    const auto pressed = active && ready_ ? inputs & ~previous_ : 0u;
    const bool modified = (inputs & previous_ & rightStickTilt) != 0;
    previous_ = inputs;
    ready_ = active;
    consumed_ &= inputs;

    std::optional<XInputAction> action;
    if (pressed & XINPUT_GAMEPAD_LEFT_THUMB) {
        action = XInputAction::fastForward;
    } else if (pressed & XINPUT_GAMEPAD_RIGHT_THUMB) {
        action = XInputAction::fullscreen;
    } else if (modified) {
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            if (pressed & bindings[i]) {
                consumed_ |= bindings[i];
                action = stateShortcutActions[i];
                break;
            }
        }
    }
    return {inputs & ~(rightStickTilt | reservedStickPresses | consumed_), action};
}

InputBindings defaultInputBindings() noexcept
{
    const PadBindings first{{VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, 'Z', 'X', 'C', 'Q', 'W', 'E', VK_RETURN, VK_SHIFT},
        {XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B,
            XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_RIGHT_SHOULDER,
            XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_BACK}, 0};
    return {{first, PadBindings{{}, first.buttons, 1}},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, xinputLeftTrigger, xinputRightTrigger}};
}

bool assignableKey(unsigned key) noexcept
{
    if (key == keypadEnter)
        return true;
    if (key < VK_BACK || key > VK_OEM_CLEAR || (key >= '0' && key <= '9') || (key >= VK_F5 && key <= VK_F9))
        return false;
    switch (key) {
    case VK_TAB: case VK_ESCAPE: case VK_DELETE: case VK_F2:
    case VK_MENU: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN:
    case VK_PROCESSKEY: case VK_PACKET:
        return false;
    default:
        return true;
    }
}

KeyboardKey keyboardKey(WPARAM key, LPARAM flags) noexcept
{
    if (flags & (LPARAM{1} << 24))
        return key == VK_RETURN ? keypadEnter : static_cast<KeyboardKey>(key);
    if (((flags >> 16) & 0xff) == 0)
        return static_cast<KeyboardKey>(key);
    // Win32 supplies the navigation virtual keys for the numeric keypad when Num Lock is off.
    switch (key) {
    case VK_INSERT: return VK_NUMPAD0;
    case VK_END: return VK_NUMPAD1;
    case VK_DOWN: return VK_NUMPAD2;
    case VK_NEXT: return VK_NUMPAD3;
    case VK_LEFT: return VK_NUMPAD4;
    case VK_CLEAR: return VK_NUMPAD5;
    case VK_RIGHT: return VK_NUMPAD6;
    case VK_HOME: return VK_NUMPAD7;
    case VK_UP: return VK_NUMPAD8;
    case VK_PRIOR: return VK_NUMPAD9;
    case VK_DELETE: return VK_DECIMAL;
    default: return static_cast<KeyboardKey>(key);
    }
}

std::array<std::uint8_t, inputBindingsSize> encodeInputBindings(const InputBindings& bindings) noexcept
{
    std::array<std::uint8_t, inputBindingsSize> bytes{};
    auto out = bytes.begin();
    const auto writeMask = [&](std::uint32_t mask) {
        for (unsigned shift = 0; shift < 32; shift += 8)
            *out++ = static_cast<std::uint8_t>(mask >> shift);
    };
    *out++ = 3;
    for (const auto& pad : bindings.pads) {
        *out++ = pad.slot;
        for (const auto key : pad.keys) {
            *out++ = static_cast<std::uint8_t>(key);
            *out++ = static_cast<std::uint8_t>(key >> 8);
        }
        for (const auto mask : pad.buttons)
            writeMask(mask);
    }
    for (const auto mask : bindings.shortcuts)
        writeMask(mask);
    return bytes;
}

std::optional<InputBindings> decodeInputBindings(std::span<const std::uint8_t> bytes) noexcept
{
    const bool legacy = bytes.size() == legacyBindingsSize && bytes.front() == 1;
    const bool previous = bytes.size() == padBindingsSize && bytes.front() == 2;
    const bool current = bytes.size() == inputBindingsSize && bytes.front() == 3;
    if (!legacy && !previous && !current)
        return std::nullopt;
    auto in = bytes.begin() + 1;
    const auto readMask = [&] {
        std::uint32_t mask{};
        for (unsigned shift = 0; shift < 32; shift += 8)
            mask |= std::uint32_t(*in++) << shift;
        return mask;
    };
    auto bindings = defaultInputBindings();
    for (auto& pad : bindings.pads) {
        pad.slot = *in++;
        if (pad.slot > disabledXInput)
            return std::nullopt;
        for (auto& key : pad.keys) {
            key = *in++;
            if (!legacy)
                key |= static_cast<KeyboardKey>(*in++) << 8;
            if (key == VK_F9)
                key = 0; // Keep the other bindings when the former game key becomes a shortcut.
            if (key && !assignableKey(key))
                return std::nullopt;
        }
        if (legacy)
            in += firstActionControl * 4;
        for (auto& mask : pad.buttons) {
            mask = readMask();
            if (std::ranges::find(choices, mask, &XInputChoice::mask) == std::end(choices)) {
                if (!legacy)
                    return std::nullopt;
                mask = 0;
            }
        }
    }
    if (current) {
        for (auto& mask : bindings.shortcuts) {
            mask = readMask();
            if ((mask & reservedStickPresses) || std::ranges::find(choices, mask, &XInputChoice::mask) == std::end(choices))
                return std::nullopt;
        }
    }
    return bindings;
}

std::uint32_t gamepadInputs(const XINPUT_GAMEPAD& raw) noexcept
{
    std::uint32_t inputs = raw.wButtons;
    if (raw.sThumbLY > XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) inputs |= stickLeftUp;
    if (raw.sThumbLY < -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) inputs |= stickLeftDown;
    if (raw.sThumbLX < -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) inputs |= stickLeftLeft;
    if (raw.sThumbLX > XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) inputs |= stickLeftRight;
    if (raw.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) inputs |= xinputLeftTrigger;
    if (raw.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) inputs |= xinputRightTrigger;
    const std::int64_t x = raw.sThumbRX, y = raw.sThumbRY;
    if (x * x + y * y > XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE * XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE)
        inputs |= rightStickTilt;
    return inputs;
}

std::uint32_t pollXInput(unsigned slot) noexcept
{
    XINPUT_STATE state{};
    return slot < XUSER_MAX_COUNT && XInputGetState(slot, &state) == ERROR_SUCCESS ? gamepadInputs(state.Gamepad) : 0;
}

std::uint16_t mappedButtons(const PadBindings& bindings, const HeldKeys& keys, std::uint32_t gamepad) noexcept
{
    std::uint16_t buttons{};
    for (std::size_t i = 0; i < std::size(padControls); ++i) {
        const auto mask = i < firstActionControl ? fixedDirections[i] : bindings.buttons[i - firstActionControl];
        if ((bindings.keys[i] && keys[bindings.keys[i]]) || (mask & gamepad))
            buttons |= padBit(padControls[i].button);
    }
    return buttons;
}

} // namespace acemd::win32
