#include "TouchControl.hpp"
#include <cstdlib>
#include <iostream>

#define CHECK(expression) do { if (!(expression)) { std::cerr << __LINE__ << ": " #expression "\n"; std::exit(1); } } while (false)

int main() {
    CHECK(touch_frame_step(0, 1, 720) == 719);
    CHECK(touch_frame_step(719, -1, 720) == 0);
    CHECK(touch_frame_step(0, 721, 720) == 719);
    CHECK(touch_frame_step(0, 1, 0) == 0);

    ObdTouchInertia right, left;
    right.press(0); left.press(0);
    for (uint32_t tick = 20; tick <= 100; tick += 20) {
        right.sample(20, tick);
        left.sample(-20, tick);
    }
    right.release(100); left.release(100);
    int32_t coast = 0;
    for (uint32_t tick = 116; tick <= 800; tick += 16) {
        const int32_t forward = right.advance(tick);
        const int32_t backward = left.advance(tick);
        CHECK(forward >= 0 && forward == -backward);
        coast += forward;
    }
    CHECK(coast > 0 && touch_frame_step(0, coast, 720) == 720u - coast);
    CHECK(right.advance(1000) == 0);

    right.press(0); right.sample(20, 20); right.release(121);
    CHECK(right.advance(200) == 0); // A pause before lifting does not coast.
    right.press(0); right.release(20);
    CHECK(right.advance(100) == 0); // A tap stays still.
    right.press(0); right.sample(20, 20); right.release(20); right.cancel();
    CHECK(right.advance(100) == 0); // Opening Settings or switching modes stops inertia.

    ObdAutoControl clockwise, counterclockwise;
    clockwise.reset(0); counterclockwise.reset(0);
    int32_t forward = 0, backward = 0;
    uint32_t selected = 317;
    for (uint32_t tick = 0; tick < kAutoRevolutionMs;) {
        tick += tick % 3 ? 16 : 47;
        if (tick > kAutoRevolutionMs) tick = kAutoRevolutionMs;
        const int32_t a = clockwise.advance(tick, 720, 1);
        const int32_t b = counterclockwise.advance(tick, 720, -1);
        CHECK(a == -b);
        forward += a; backward += b;
        selected = touch_frame_step(selected, a, 720);
    }
    CHECK(forward == 720 && backward == -720 && selected == 317);
    clockwise.reset(20000); // Settings pauses the clock without a hidden-time jump.
    CHECK(clockwise.advance(20000, 720, 1) == 0);
    CHECK(clockwise.advance(20032, 720, -1) == -1);
    std::cout << "Touch direction and inertia: passed\n";
}
