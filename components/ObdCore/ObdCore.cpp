#include "ObdCore.hpp"
#include <algorithm>

namespace obd {
namespace {
Value fresh(Value v, Millis now) {
    v.valid = v.valid && now >= v.received && now - v.received < kDataTimeout;
    return v;
}
}
void Perfect::reset() {
    phase_ = EffectPhase::Ready;
    below_ = false;
    started_ = 0;
}
void Perfect::update(Millis now, const Value &rpm, uint16_t target) {
    if (phase_ == EffectPhase::Playing) {
        if (now - started_ < kEffectDuration) return;
        phase_ = EffectPhase::Cooldown;
    }
    if (phase_ == EffectPhase::Cooldown) {
        // A low/high crossing during playback or cooldown cannot arm a replay.
        if (now - started_ < kEffectDuration + kCooldownDuration) return;
        phase_ = EffectPhase::Ready;
        below_ = false;
    }
    if (!rpm.valid) { below_ = false; return; }
    if (rpm.value < target) { below_ = true; return; }
    if (below_) {
        phase_ = EffectPhase::Playing;
        started_ = now;
        below_ = false;
    }
}
TargetEditor::TargetEditor(uint16_t stored)
    : current_(stored >= 1 && stored <= 9999 ? stored : kDefaultTarget),
      candidate_(current_) {}
void TargetEditor::begin() {
    if (editing_) return;
    candidate_ = current_;
    selected_ = 0;
    editing_ = true;
}
void TargetEditor::select(unsigned digit) { if (digit < 4) selected_ = digit; }
void TargetEditor::adjust(int direction) {
    if (!editing_ || !direction) return;
    const int digit = candidate_ / weights_[selected_] % 10;
    set_digit((digit + (direction > 0 ? 1 : 9)) % 10);
}
void TargetEditor::set_digit(unsigned value) {
    if (!editing_ || value > 9) return;
    const int weight = weights_[selected_];
    const int digit = candidate_ / weight % 10;
    candidate_ = static_cast<uint16_t>(candidate_ + (static_cast<int>(value) - digit) * weight);
}
bool TargetEditor::saved() {
    if (!editing_ || !can_save()) return false;
    current_ = candidate_;
    editing_ = false;
    return true;
}
void Engine::real_connected(bool connected) {
    connected_ = connected;
    if (!connected) real_ = {};
}
bool Engine::publish(Field field, int value, Millis now) {
    Value *destination = nullptr;
    int minimum = 0, maximum = 0;
    switch (field) {
    case Field::Rpm: destination = &real_.rpm; maximum = 65535; break;
    case Field::Speed: destination = &real_.speed; maximum = 255; break;
    case Field::Coolant: destination = &real_.coolant; minimum = -40; maximum = 215; break;
    case Field::Load: destination = &real_.load; maximum = 100; break;
    }
    if (!destination || !connected_ || value < minimum || value > maximum) return false;
    *destination = {value, true, now};
    return true;
}
void Engine::set_target(uint16_t target) {
    if (!target || target > 9999 || target == target_) return;
    target_ = target;
    perfect_.disarm();
}
Telemetry Engine::selected_data(Millis now) const {
    if (source_ == Source::Phone) {
        constexpr int simulated_coolant_celsius = 90;
        return {{phone_rpm_, true, now}, {(phone_rpm_ * 50 + 2000) / 4000, true, now},
                {simulated_coolant_celsius, true, now}, {}};
    }
    if (!connected_) return {};
    return {fresh(real_.rpm, now), fresh(real_.speed, now),
            fresh(real_.coolant, now), fresh(real_.load, now)};
}
void Engine::tick(Millis now) {
    if (!clock_started_) { last_tick_ = now; clock_started_ = true; }
    if (now < last_tick_) return;
    if (source_ == Source::Phone) {
        const Millis end = std::min(now, lease_until_);
        if (end > last_tick_) {
            // 1000 RPM/second = 1 RPM/ms. Integrate only the live lease interval.
            const int delta = static_cast<int>(std::min<Millis>(end - last_tick_, 9999));
            if (brake_) phone_rpm_ = std::max(0, phone_rpm_ - delta);
            else if (throttle_) phone_rpm_ = std::min(9999, phone_rpm_ + delta);
        }
        if (now >= lease_until_) throttle_ = brake_ = false;
    }
    last_tick_ = now;
    perfect_.update(now, selected_data(now).rpm, target_);
}
void Engine::buttons(bool throttle, bool brake, Millis now) {
    tick(now);
    if ((throttle || brake) && source_ != Source::Phone) {
        source_ = Source::Phone;
        perfect_.disarm();
    }
    throttle_ = throttle;
    brake_ = brake;
    lease_until_ = now + kButtonLease;
    // Arm a crossing at the initial low sample before the next integration tick.
    perfect_.update(now, selected_data(now).rpm, target_);
}
void Engine::release(Millis now) { buttons(false, false, now); }
void Engine::restore_real(Millis now) {
    tick(now);
    throttle_ = brake_ = false;
    source_ = Source::Real;
    perfect_.disarm();
}
Snapshot Engine::snapshot(Millis now) const {
    Snapshot s;
    s.source = source_;
    s.data = selected_data(now);
    s.connected = source_ == Source::Phone || connected_;
    s.target = target_;
    s.effect = perfect_.phase();
    if (s.data.rpm.valid) {
        s.gauge_position = std::min(float(kGaugeCells - 1), s.data.rpm.value * float(kPerfectCell) / target_);
        // Visual speed, independent of road speed and the user-defined Perfect target.
        s.wheel_turns_per_second = std::min(1.0f, s.data.rpm.value / 8000.0f);
    }
    if (s.effect == EffectPhase::Playing && now >= perfect_.started())
        s.effect_frame = std::min<Millis>(32, (now - perfect_.started()) * 33 / kEffectDuration);
    return s;
}
bool Controller::open(uint32_t token, Millis now, Engine &engine) {
    if (!token || (token_ && now - seen_ < kButtonLease)) return false;
    engine.release(now);
    token_ = token;
    sequence_ = 0;
    seen_ = now;
    return true;
}
bool Controller::command(uint32_t token, uint32_t sequence, unsigned buttons,
                         bool restore, Millis now, Engine &engine) {
    if (!token_ || token != token_ || !sequence || sequence <= sequence_ ||
        now - seen_ >= kButtonLease || buttons > 3 || (restore && buttons)) return false;
    sequence_ = sequence;
    seen_ = now;
    if (restore) engine.restore_real(now);
    else engine.buttons(buttons & 1, buttons & 2, now);
    return true;
}
} // namespace obd
