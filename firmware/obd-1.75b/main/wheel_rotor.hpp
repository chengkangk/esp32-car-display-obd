#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace app {
struct WheelMotion {
    float phase = 0, speed = 0;

    // Integrate the exponential speed curve over the actual frame interval.
    // A delayed refresh must not apply the final speed to the whole interval.
    void advance(float target, float seconds) {
        constexpr float tau = 0.085f;
        const float delta = (target - speed) * (1.f - std::exp(-seconds / tau));
        phase += target * seconds - tau * delta;
        phase -= std::floor(phase);
        speed += delta;
        if (std::abs(target - speed) < 0.001f) speed = target;
    }
};

struct WheelRotor {
    static constexpr int side = 320, pitch = side;
    static constexpr unsigned turn = 65536;
    uint16_t *texture = nullptr;
    uint16_t inset[side] = {};
    void prepare(const uint16_t *src, uint16_t *storage) {
        std::copy_n(src, side*side, storage);
        texture = storage;
        for (int y = 0; y < side; ++y) {
            const int dy = 2*y - 319;
            int x = 0;
            while (x < side/2 && (2*x-319)*(2*x-319) + dy*dy > 319*319+1) ++x;
            inset[y] = x;
        }
    }

    struct Rotation {
        int c, s;
        explicit Rotation(unsigned phase) {
            const float angle = phase * (6.28318530718f / turn);
            c = std::lround(std::cos(angle) * 32768.f);
            s = std::lround(std::sin(angle) * 32768.f);
        }
    };

    // Inverse mapping around (159.5,159.5), Q16. Native strips include
    // black padding outside the circle, never sample outside the texture.
    template<bool panel>
    __attribute__((optimize("O3")))
    void strip(uint16_t *dst, Rotation rot, int top, int end, int margin) const {
        constexpr int center = 160 * 65536;
        const auto *src = texture;
        for (int y = top; y < end; ++y) {
            const int first = inset[y];
            const int dx = 2*first - 319, dy = 2*y - 319;
            int u = center + dx*rot.c + dy*rot.s;
            int v = center - dx*rot.s + dy*rot.c;
            for (int i = margin; i < first; ++i) *dst++ = 0;
            for (int x = first; x < side-first; ++x, u += 2*rot.c, v -= 2*rot.s) {
                const uint16_t value = src[(v >> 16)*pitch + (u >> 16)];
                *dst++ = panel ? __builtin_bswap16(value) : value;
            }
            for (int i = margin; i < first; ++i) *dst++ = 0;
        }
    }
    void render(uint16_t *dst, unsigned phase) const {
        strip<false>(dst, Rotation(phase), 0, side, 0);
    }
};
} // namespace app
