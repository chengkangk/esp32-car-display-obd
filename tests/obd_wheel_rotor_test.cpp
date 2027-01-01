#include "../firmware/obd-1.75b/main/wheel_rotor.hpp"
#include <cassert>
#include <vector>

int main() {
    using app::WheelRotor;
    std::vector<uint16_t> src(320*320), out(src.size()), texture(640*640);
    src[30*320+159] = 0xffff;
    WheelRotor rotor;
    rotor.prepare(src.data(), texture.data());
    rotor.render(out.data(), 0);
    assert(out == src);
    rotor.render(out.data(), WheelRotor::turn / 4);
    assert(out[159*320+289] == 0xffff && out[30*320+159] == 0);
    rotor.render(out.data(), WheelRotor::turn / 2);
    assert(out[289*320+160] == 0xffff);
    rotor.render(out.data(), 3*WheelRotor::turn / 4);
    assert(out[160*320+30] == 0xffff);
    for (unsigned phase = 0; phase < WheelRotor::turn; phase += 173) {
        rotor.render(out.data(), phase);
        assert(!out.front() && !out.back());
    }
    rotor.render(out.data(), 0);
    assert(out == src);
}
