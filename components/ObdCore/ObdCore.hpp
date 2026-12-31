#pragma once

#include <cstdint>

namespace obd {
using Millis = uint64_t; // Monotonic time; never wall clock.
constexpr uint16_t kDefaultTarget = 4000;
constexpr Millis kDataTimeout = 2000;
constexpr Millis kButtonLease = 750;
constexpr Millis kEffectDuration = 3000;
constexpr Millis kCooldownDuration = 1000;
constexpr unsigned kGaugeCells = 49;
constexpr unsigned kPerfectCell = 29; // Zero-based: 30-02.png aligns with the orange line.

enum class Source { Real, Phone };
enum class Field { Rpm, Speed, Coolant, Load };
struct Value {
    int value = 0;
    bool valid = false;
    Millis received = 0;
};
struct Telemetry {
    Value rpm, speed, coolant, load;
};
enum class EffectPhase { Ready, Playing, Cooldown };
class Perfect {
public:
    void reset();
    void disarm() { below_ = false; } // Preserve an effect already in progress.
    void update(Millis now, const Value &rpm, uint16_t target);
    Millis started() const { return started_; }
    EffectPhase phase() const { return phase_; }
private:
    EffectPhase phase_ = EffectPhase::Ready;
    Millis started_ = 0;
    bool below_ = false;
};

class TargetEditor {
public:
    explicit TargetEditor(uint16_t stored = kDefaultTarget);
    void begin();
    void select(unsigned digit);
    void adjust(int direction);
    void set_digit(unsigned value);
    // Call only after durable storage succeeds. Failure leaves the editor open.
    bool saved();
    bool editing() const { return editing_; }
    bool can_save() const { return candidate_ > 0; }
    uint16_t current() const { return current_; }
    uint16_t candidate() const { return candidate_; }
    unsigned selected() const { return selected_; }
private:
    static constexpr int weights_[4] = {1000, 100, 10, 1};
    uint16_t current_, candidate_;
    unsigned selected_ = 0;
    bool editing_ = false;
};

struct Snapshot {
    Source source = Source::Real;
    Telemetry data;
    bool connected = false;
    uint16_t target = kDefaultTarget;
    EffectPhase effect = EffectPhase::Ready;
    float gauge_position = 0;
    float wheel_turns_per_second = 0;
    unsigned effect_frame = 0;
};

class Engine {
public:
    void real_connected(bool connected);
    bool publish(Field field, int value, Millis now);
    void set_target(uint16_t target);
    void tick(Millis now);
    // Only nonzero buttons select phone input. Brake wins when both are down.
    void buttons(bool throttle, bool brake, Millis now);
    void release(Millis now);
    void restore_real(Millis now);
    Snapshot snapshot(Millis now) const;
private:
    Telemetry real_;
    bool connected_ = false;
    Source source_ = Source::Real;
    uint16_t target_ = kDefaultTarget;
    int phone_rpm_ = 800;
    bool throttle_ = false, brake_ = false;
    bool clock_started_ = false;
    Millis last_tick_ = 0, lease_until_ = 0;
    Perfect perfect_;
    Telemetry selected_data(Millis now) const;
};

// One controller owns a short lease. A session never switches the data source.
// Sequence numbers make stale/reordered requests harmless; a new session clears
// held buttons. Clients must get a new session after a connection failure.
class Controller {
public:
    bool open(uint32_t token, Millis now, Engine &engine);
    bool command(uint32_t token, uint32_t sequence, unsigned buttons,
                 bool restore, Millis now, Engine &engine);
private:
    uint32_t token_ = 0, sequence_ = 0;
    Millis seen_ = 0;
};
} // namespace obd
