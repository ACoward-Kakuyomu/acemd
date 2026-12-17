#include "win32/input_bindings.h"

#include <iostream>
#include <stdexcept>

using namespace acemd;
using namespace acemd::win32;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

int main()
{
    try {
        auto bindings = defaultInputBindings();
        HeldKeys keys;
        keys.set('Z');
        require(mappedButtons(bindings.pads[0], keys, 0) == padBit(PadButton::a)
            && mappedButtons(bindings.pads[1], keys, 0) == 0, "Default keyboard player changed");
        XINPUT_GAMEPAD raw{};
        raw.sThumbLY = XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE + 1;
        raw.wButtons = XINPUT_GAMEPAD_X;
        require(mappedButtons(bindings.pads[0], {}, gamepadInputs(raw)) == (padBit(PadButton::a) | padBit(PadButton::up)),
            "Default XInput mapping or stick directions changed");
        for (const auto& pad : bindings.pads) {
            require(mappedButtons(pad, {}, XINPUT_GAMEPAD_X) == padBit(PadButton::a)
                && mappedButtons(pad, {}, XINPUT_GAMEPAD_A) == padBit(PadButton::b)
                && mappedButtons(pad, {}, XINPUT_GAMEPAD_B) == padBit(PadButton::c),
                "Default XInput face buttons must map X, A, B to Mega Drive A, B, C");
        }

        // Index 4 is the Mega Drive A button. Map one host key and a trigger to P2.
        bindings.pads[0].keys[4] = 0;
        bindings.pads[1].keys[4] = 'Z';
        bindings.pads[1].slot = 3;
        bindings.pads[1].buttons[0] = xinputLeftTrigger;
        bindings.pads[1].keys[10] = keypadEnter;
        const auto serialized = encodeInputBindings(bindings);
        const auto restored = decodeInputBindings(serialized);
        require(restored && *restored == bindings, "Both players' input settings did not round trip");
        require(mappedButtons(restored->pads[0], keys, 0) == 0 && mappedButtons(restored->pads[1], keys, 0) == padBit(PadButton::a),
            "Both players' keyboard mappings overlapped");
        raw = {};
        raw.bLeftTrigger = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
        require(mappedButtons(restored->pads[1], {}, gamepadInputs(raw)) == 0, "Trigger threshold changed");
        raw.bLeftTrigger++;
        raw.sThumbLY = 32767;
        require(mappedButtons(restored->pads[1], {}, gamepadInputs(raw)) == (padBit(PadButton::a) | padBit(PadButton::up)),
            "Rebound trigger disrupted the fixed stick direction");

        XInputButtonCapture capture;
        capture.begin(XINPUT_GAMEPAD_A);
        require(capture.update(XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_UP) == 0,
            "An already-held button or fixed direction was captured");
        require(capture.update(0) == 0 && capture.update(XINPUT_GAMEPAD_B) == XINPUT_GAMEPAD_B,
            "A newly pressed face button was not captured");
        capture.begin(XINPUT_GAMEPAD_B);
        require(capture.update(XINPUT_GAMEPAD_B) == 0 && capture.update(XINPUT_GAMEPAD_B | xinputLeftTrigger) == xinputLeftTrigger,
            "Advancing to the next field repeated the old button or missed the trigger");

        const auto defaults = defaultInputBindings().shortcuts;
        require(defaults == StateShortcutBindings{XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
            xinputLeftTrigger, xinputRightTrigger}, "Default state shortcut bindings changed");
        XInputShortcuts shortcuts;
        raw = {};
        const auto sample = [&](bool active = true) { return shortcuts.update(defaults, gamepadInputs(raw), active); };
        sample();
        raw.wButtons = XINPUT_GAMEPAD_LEFT_THUMB;
        const auto fast = sample();
        require(fast.action == XInputAction::fastForward && fast.gamepad == 0 && !sample().action,
            "Left stick click did not toggle once as a reserved input");
        raw.wButtons = XINPUT_GAMEPAD_RIGHT_THUMB;
        require(sample().action == XInputAction::fullscreen, "Right stick click did not toggle fullscreen");
        raw.wButtons = XINPUT_GAMEPAD_LEFT_SHOULDER;
        require(sample().gamepad == XINPUT_GAMEPAD_LEFT_SHOULDER, "Neutral right stick blocked a game button");
        raw.sThumbRX = -32768;
        require(!sample().action, "Tilting the stick with a button already held fired a shortcut");
        raw.wButtons = 0;
        sample();
        raw.wButtons = XINPUT_GAMEPAD_LEFT_SHOULDER;
        const auto save = sample();
        require(save.action == XInputAction::save && save.gamepad == 0 && !sample().action,
            "Modified button did not fire once and stay out of guest input");
        raw.sThumbRX = 0;
        require(sample().gamepad == 0, "Recentering the stick leaked a consumed button");
        raw.wButtons = 0;
        sample();
        raw.sThumbRY = 32767;
        raw.wButtons = XINPUT_GAMEPAD_RIGHT_SHOULDER;
        require(!sample().action, "A simultaneous stick tilt and press armed a shortcut");
        raw.wButtons = 0;
        sample();
        raw.bRightTrigger = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
        require(!sample().action, "A trigger below the threshold fired a shortcut");
        raw.bRightTrigger++;
        require(sample().action == XInputAction::nextSlot, "Modified right trigger did not select the next slot");
        raw.wButtons = XINPUT_GAMEPAD_RIGHT_SHOULDER;
        require(!sample(false).action && !sample().action, "An unfocused or newly refocused window fired a shortcut");

        bindings.shortcuts[0] = XINPUT_GAMEPAD_X;
        require(decodeInputBindings(encodeInputBindings(bindings)) == bindings, "Custom state shortcuts did not round trip");
        auto previous = serialized;
        previous[0] = 2;
        const auto previousBindings = decodeInputBindings(std::span(previous).first(padBindingsSize));
        require(previousBindings && previousBindings->pads[1] == bindings.pads[1] && previousBindings->shortcuts == defaults,
            "Old format lost pad settings or did not use shortcut defaults");

        require(!assignableKey(VK_F8) && !assignableKey(VK_F9) && !assignableKey('0') && assignableKey(VK_NUMPAD0)
            && assignableKey(VK_RETURN) && assignableKey(VK_SHIFT), "Keyboard shortcuts or default keys changed");
        require(keyboardKey(VK_UP, 0x01480001) == VK_UP && keyboardKey(VK_UP, 0x00480001) == VK_NUMPAD8
            && keyboardKey(VK_NUMPAD8, 0x00480001) == VK_NUMPAD8, "Up arrow and keypad 8 overlapped");
        require(keyboardKey(VK_NUMLOCK, 0x01450001) == VK_NUMLOCK && keyboardKey(VK_PAUSE, 0x00450001) == VK_PAUSE,
            "Num Lock and Pause overlapped");
        require(keyboardKey(VK_RETURN, 0x011c0001) == keypadEnter && keyboardKey(VK_RETURN, 0x001c0001) == VK_RETURN
            && keyboardKey(VK_DELETE, 0x00530001) == VK_DECIMAL, "Keypad Enter or decimal was misidentified");
        std::array<std::uint8_t, 123> legacy{};
        legacy[0] = 1;
        legacy[6] = 'V';
        legacy[30] = 0x00;
        legacy[31] = 0x20; // XInput B
        legacy[34] = 1; // D-pad up was previously assignable to the Mega Drive B button.
        const auto migrated = decodeInputBindings(legacy);
        require(migrated && migrated->pads[0].keys[4] == 'V' && migrated->pads[0].buttons[0] == XINPUT_GAMEPAD_B
            && migrated->pads[0].buttons[1] == 0, "Legacy bindings lost a supported key or button");
        auto invalid = serialized;
        invalid[0] = 0xff;
        require(!decodeInputBindings(invalid), "Unknown input settings format was accepted");
        bindings.pads[0].keys[4] = VK_F9;
        const auto withReservedF9 = decodeInputBindings(encodeInputBindings(bindings));
        require(withReservedF9 && withReservedF9->pads[0].keys[4] == 0 && withReservedF9->pads[1] == bindings.pads[1],
            "Reserving F9 discarded unrelated existing bindings");
        bindings.pads[0].keys[4] = VK_F8;
        require(!decodeInputBindings(encodeInputBindings(bindings)), "Reserved key in database was accepted");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
