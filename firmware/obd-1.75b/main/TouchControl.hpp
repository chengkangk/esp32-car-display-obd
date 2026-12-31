#pragma once
#include <cstdint>

// OBD material uses the same reverse_keep_first frame order as the base display.
// Positive finger movement therefore steps toward a lower frame index.
constexpr uint32_t touch_frame_step(uint32_t selected, int32_t frames, uint32_t count) {
    if (!count) return 0;
    const int64_t next = static_cast<int64_t>(selected) - frames;
    return static_cast<uint32_t>((next % count + count) % count);
}

// GUI-thread state only. Velocity uses the same signed frame delta as dragging.
class ObdTouchInertia {
public:
    constexpr void cancel() { *this = ObdTouchInertia{}; }
    constexpr void press(uint32_t now) { cancel(); sample_tick = move_tick = now; }
    constexpr void sample(int32_t pixels, uint32_t now) {
        const uint32_t dt = now - sample_tick;
        if (!dt) return;
        sample_tick = now;
        if (dt > 150) velocity = 0;
        const float instant = static_cast<float>(pixels) * 500.0f / dt;
        const float weight = static_cast<float>(dt) / (60.0f + dt);
        if (instant * velocity < 0) velocity = 0;
        velocity += weight * (instant - velocity);
        if (velocity > 240) velocity = 240;
        if (velocity < -240) velocity = -240;
        if (pixels) move_tick = now;
    }
    constexpr void release(uint32_t now) {
        if (now - move_tick > 100 || (velocity < 8 && velocity > -8)) { cancel(); return; }
        started = now; elapsed = 0; remainder = 0; active = true;
    }
    constexpr int32_t advance(uint32_t now) {
        if (!active) return 0;
        uint32_t end = now - started;
        if (end > 700) end = 700;
        const float dt = static_cast<float>(end - elapsed);
        remainder += velocity * dt / 1000.0f *
                     (1.0f - static_cast<float>(end + elapsed) / 1400.0f);
        elapsed = end;
        const int32_t frames = static_cast<int32_t>(remainder);
        remainder -= frames;
        if (end == 700) active = false;
        return frames;
    }
private:
    float velocity = 0, remainder = 0;
    uint32_t sample_tick = 0, move_tick = 0, started = 0, elapsed = 0;
    bool active = false;
};

constexpr uint32_t kAutoRevolutionMs = 13500;

// Same GUI-timer producer as the base Car Display. Signed steps feed the same
// reverse_keep_first frame selector used by Touch.
class ObdAutoControl {
public:
    constexpr void reset(uint32_t now) { tick = now; remainder = 0; }
    constexpr int32_t advance(uint32_t now, uint32_t count, int direction) {
        const uint32_t elapsed = now - tick;
        tick = now;
        if (!count || !direction) { remainder = 0; return 0; }
        const uint64_t total = uint64_t(elapsed) * count + remainder;
        remainder = static_cast<uint32_t>(total % kAutoRevolutionMs);
        const int32_t steps = static_cast<int32_t>((total / kAutoRevolutionMs) % count);
        return direction < 0 ? -steps : steps;
    }
private:
    uint32_t tick = 0, remainder = 0;
};
