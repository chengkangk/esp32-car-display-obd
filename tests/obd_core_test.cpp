#include "ObdCore.hpp"
#include <cstdlib>
#include <iostream>

#define CHECK(expression) do { if (!(expression)) { std::cerr << __LINE__ << ": " #expression "\n"; std::exit(1); } } while (false)
using namespace obd;
void perfect_timing() {
    Perfect p;
    p.update(0, {4000, true, 0}, 4000);
    CHECK(p.phase() == EffectPhase::Ready); // Connecting above target is no crossing.
    p.update(1, {3999, true, 1}, 4000);
    p.update(2, {4000, true, 2}, 4000);
    CHECK(p.phase() == EffectPhase::Playing);
    p.update(500, {}, 4000); // Loss of input cannot truncate the effect.
    p.update(2500, {1000, true, 2500}, 4000);
    p.update(3001, {5000, true, 3001}, 4000);
    CHECK(p.phase() == EffectPhase::Playing);
    p.update(3002, {1000, true, 3002}, 4000);
    CHECK(p.phase() == EffectPhase::Cooldown);
    p.update(3500, {5000, true, 3500}, 4000);
    p.update(4002, {5000, true, 4002}, 4000);
    CHECK(p.phase() == EffectPhase::Ready);
    p.update(4003, {3999, true, 4003}, 4000);
    p.update(4004, {4000, true, 4004}, 4000);
    CHECK(p.phase() == EffectPhase::Playing);
    p.reset();
    p.update(5000, {1, true, 0}, 4000);
    p.update(5001, {}, 4000);
    p.update(5002, {5000, true, 0}, 4000);
    CHECK(p.phase() == EffectPhase::Ready);
}
void editing() {
    TargetEditor e(0);
    CHECK(e.current() == 4000);
    e.begin();
    e.select(0);
    for (int i = 0; i < 4; ++i) e.adjust(-1);
    CHECK(e.candidate() == 0 && !e.can_save() && !e.saved());
    CHECK(e.current() == 4000 && e.editing());
    e.select(3); e.adjust(-1);
    CHECK(e.candidate() == 9); // Borrow never changes adjacent digits.
    e.adjust(1); CHECK(e.candidate() == 0);
    e.adjust(1); CHECK(e.saved() && e.current() == 1 && !e.editing());
    e.begin(); e.select(0); e.adjust(-1);
    CHECK(e.candidate() == 9001 && e.current() == 1);
    e.select(1); e.set_digit(7);
    CHECK(e.candidate() == 9701 && e.current() == 1);
    e.set_digit(10);
    CHECK(e.candidate() == 9701);
    TargetEditor restarted(e.current());
    CHECK(restarted.current() == 1);
}
void data_and_scale() {
    Engine e;
    CHECK(!e.publish(Field::Rpm, 1000, 0));
    e.real_connected(true);
    CHECK(e.publish(Field::Rpm, 2000, 100));
    CHECK(e.publish(Field::Speed, 50, 200));
    CHECK(!e.publish(Field::Coolant, 216, 200));
    e.tick(200);
    auto s = e.snapshot(200);
    CHECK(s.gauge_position == 14.5f && s.wheel_turns_per_second == 1.5f);
    e.set_target(8000);
    CHECK(e.snapshot(200).wheel_turns_per_second == 0.75f);
    e.set_target(4000);
    CHECK(!s.data.coolant.valid && !s.data.load.valid);
    CHECK(!e.snapshot(2100).data.rpm.valid && e.snapshot(2100).data.speed.valid);
    CHECK(e.snapshot(2100).wheel_turns_per_second == 0);
    CHECK(e.publish(Field::Speed, 0, 2110));
    CHECK(e.publish(Field::Rpm, 4000, 2110));
    CHECK(e.snapshot(2110).gauge_position == 29);
    CHECK(e.snapshot(2110).wheel_turns_per_second == 3.0f);
    CHECK(e.publish(Field::Rpm, 65535, 2200));
    CHECK(e.snapshot(2200).gauge_position == 48);
    CHECK(e.snapshot(2200).wheel_turns_per_second == 3.0f);
    e.set_target(1); CHECK(e.snapshot(2200).target == 1);
    e.real_connected(false);
    CHECK(!e.snapshot(2200).data.rpm.valid);
    e.real_connected(true);
    CHECK(!e.snapshot(2200).data.speed.valid);
}
void source_switch_during_effect() {
    Engine e;
    e.real_connected(true);
    e.publish(Field::Rpm, 3000, 0); e.tick(0);
    e.publish(Field::Rpm, 4000, 10); e.tick(10);
    CHECK(e.snapshot(10).effect == EffectPhase::Playing);
    e.buttons(true, false, 20);
    e.restore_real(30);
    e.set_target(5000);
    e.real_connected(false);
    e.tick(3009);
    CHECK(e.snapshot(3009).effect == EffectPhase::Playing);
    e.tick(3010);
    CHECK(e.snapshot(3010).effect == EffectPhase::Cooldown);
}
void simulation_and_lease() {
    Engine e;
    Controller c;
    CHECK(c.open(7, 0, e));
    CHECK(e.snapshot(0).source == Source::Real);
    CHECK(!c.open(8, 100, e));
    CHECK(c.command(7, 1, 1, false, 10, e));
    CHECK(e.snapshot(10).data.coolant.valid && e.snapshot(10).data.coolant.value == 90);
    e.tick(510); CHECK(e.snapshot(510).data.rpm.value == 1300);
    CHECK(c.command(7, 2, 3, false, 510, e));
    e.tick(710); CHECK(e.snapshot(710).data.rpm.value == 1100);
    CHECK(!c.command(7, 1, 1, false, 710, e));
    e.tick(5000); // Includes only 550 remaining ms of the brake lease.
    CHECK(e.snapshot(5000).data.rpm.value == 550);
    CHECK(e.snapshot(5000).source == Source::Phone);
    CHECK(!c.command(7, 3, 1, false, 5000, e));
    CHECK(c.open(8, 5000, e));
    CHECK(!c.command(7, 4, 1, false, 5001, e));
    CHECK(c.command(8, 1, 0, true, 5001, e));
    CHECK(e.snapshot(5001).source == Source::Real && !e.snapshot(5001).data.rpm.valid);
    CHECK(!e.snapshot(5001).data.coolant.valid);
    e.buttons(true, false, 5100);
    for (Millis t = 5300; t < 16000; t += 200) e.buttons(true, false, t);
    CHECK(e.snapshot(16000).data.rpm.value == 9999);
    CHECK(e.snapshot(16000).data.speed.value == 125);
    e.buttons(false, true, 16000);
    for (Millis t = 16200; t <= 27000; t += 200) e.buttons(false, true, t);
    CHECK(e.snapshot(27000).data.rpm.value == 0 && e.snapshot(27000).wheel_turns_per_second == 0);
}
int main() {
    perfect_timing(); editing(); data_and_scale(); source_switch_during_effect(); simulation_and_lease();
    std::cout << "OBD core: all scenarios passed\n";
}
