#pragma once
#include <switch.h>
#include <cstddef>
#include <cstdint>

namespace brls {
// HID may reconnect the two halves as separate players, including a JoyDual
// slot with only one side present. Never split an existing complete pair.
class JoyPair {
    int first = -1, second = -1;
    unsigned attempts = 0;
    std::uint64_t due = 0;

public:
    template<std::size_t N>
    void update(const PadState& handheld, const PadState (&pads)[N], std::uint64_t now) {
        int left = -1, right = -1;
        bool ambiguous = handheld.active_handheld;
        for (std::size_t i = 0; i < N && !ambiguous; ++i) {
            const auto& pad = pads[i];
            if (!padIsConnected(&pad)) continue;
            const auto attr = padGetAttributes(&pad);
            if (attr & (HidNpadAttribute_IsWired | HidNpadAttribute_IsLeftWired | HidNpadAttribute_IsRightWired)) {
                ambiguous = true;
                break;
            }
            const auto style = padGetStyleSet(&pad);
            const auto sides = attr & (HidNpadAttribute_IsLeftConnected | HidNpadAttribute_IsRightConnected);
            const bool isLeft = style == HidNpadStyleTag_NpadJoyLeft ||
                (style == HidNpadStyleTag_NpadJoyDual && sides == HidNpadAttribute_IsLeftConnected);
            const bool isRight = style == HidNpadStyleTag_NpadJoyRight ||
                (style == HidNpadStyleTag_NpadJoyDual && sides == HidNpadAttribute_IsRightConnected);
            if (isLeft && left < 0) left = static_cast<int>(i);
            else if (isRight && right < 0) right = static_cast<int>(i);
            else ambiguous = true;
        }
        if (ambiguous || left < 0 || right < 0 || appletGetFocusState() != AppletFocusState_InFocus) {
            first = second = -1;
            return;
        }
        const int low = left < right ? left : right;
        const int high = left < right ? right : left;
        if (first != low || second != high) {
            first = low;
            second = high;
            attempts = 0;
            due = now + 500000;
        }
        if (attempts >= 3 || now < due) return;
        ++attempts;
        due = now + 1500000;
        const auto a = static_cast<HidNpadIdType>(first);
        const auto b = static_cast<HidNpadIdType>(second);
        // Keep the lower player number. The system may merge on its own
        // during assignment, so always check the next HID snapshot.
        if (R_FAILED(hidSetNpadJoyAssignmentModeDual(a))) return;
        if (R_FAILED(hidSetNpadJoyAssignmentModeDual(b))) return;
        hidMergeSingleJoyAsDualJoy(a, b);
    }
};
}
