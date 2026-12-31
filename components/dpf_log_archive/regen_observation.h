#pragma once
#include <cstdint>
#include <algorithm>

namespace esphome::dpf_log_archive {

// Observations only. These never feed RegenEstimator or its warnings.
// All values are the sampled values, not an ECU regeneration status.
enum class ObservationPhase : uint8_t {
  UNAVAILABLE, BEFORE_ALARM, HOT_ALARM, AFTER_RESET_HOT, COOLING, AFTER_ALARM
};
inline const char *phase_name(ObservationPhase phase) {
  switch (phase) {
    case ObservationPhase::BEFORE_ALARM: return "before_alarm";
    case ObservationPhase::HOT_ALARM: return "hot_alarm";
    case ObservationPhase::AFTER_RESET_HOT: return "after_reset_hot";
    case ObservationPhase::COOLING: return "cooling";
    case ObservationPhase::AFTER_ALARM: return "after_alarm";
    default: return "unavailable";
  }
}
struct ObservationSample {
  uint32_t ms, distance_m;
  int32_t calc_cg, meas_cg;
  float egt3_c;
  uint8_t alarm_state;
  bool egt_valid, distance_valid, soot_valid;
};
struct ObservationResult {
  ObservationPhase phase{ObservationPhase::UNAVAILABLE};
  bool reset_marker{false}, soot_drop_marker{false};
};
class RegenObservation {
 public:
  ObservationResult update(const ObservationSample &s) {
    ObservationResult result{};
    const bool continuous = previous_seen_ && uint32_t(s.ms - previous_ms_) <= 10000;
    const bool valid = s.egt_valid && s.egt3_c >= -40 && s.egt3_c <= 1200 && s.alarm_state != 0;
    if (!continuous || !valid) {
      previous_distance_valid_ = false;
      peak_valid_ = false;
      decline_pending_ = false;
    }
    if (valid) {
      if (s.alarm_state == 2) alarm_seen_ = true;
      // At least 1 km downward step between adjacent fresh samples.
      if (alarm_seen_ && !reset_seen_ && s.distance_valid && previous_distance_valid_ &&
          previous_distance_m_ >= s.distance_m && previous_distance_m_ - s.distance_m >= 1000) {
        reset_seen_ = result.reset_marker = true;
        reset_ms_ = s.ms;
      }
      if (s.soot_valid) {
        if (!peak_valid_) {
          peak_calc_cg_ = s.calc_cg;
          peak_meas_cg_ = s.meas_cg;
          peak_valid_ = true;
        } else {
          peak_calc_cg_ = std::max(peak_calc_cg_, s.calc_cg);
          peak_meas_cg_ = std::max(peak_meas_cg_, s.meas_cg);
        }
        // Both channels at least 2 g below their observed segment peaks,
        // twice in adjacent samples. This is corroboration, not a flag.
        const bool decline = alarm_seen_ && peak_calc_cg_ - s.calc_cg >= 200 &&
                             peak_meas_cg_ - s.meas_cg >= 200;
        if (decline && decline_pending_ && uint32_t(s.ms - decline_ms_) >= 4000 && !soot_drop_seen_) {
          soot_drop_seen_ = result.soot_drop_marker = true;
          soot_drop_ms_ = s.ms;
        }
        if (decline && !decline_pending_) decline_ms_ = s.ms;
        decline_pending_ = decline;
      } else {
        peak_valid_ = decline_pending_ = false;
      }
      if (alarm_seen_ && s.egt3_c < 450) result.phase = ObservationPhase::COOLING;
      else if (s.alarm_state == 2) result.phase = reset_seen_ ? ObservationPhase::AFTER_RESET_HOT : ObservationPhase::HOT_ALARM;
      else result.phase = alarm_seen_ ? ObservationPhase::AFTER_ALARM : ObservationPhase::BEFORE_ALARM;
      previous_distance_valid_ = s.distance_valid;
      previous_distance_m_ = s.distance_m;
    }
    previous_seen_ = true;
    previous_ms_ = s.ms;
    return result;
  }
  bool reset_seen() const { return reset_seen_; }
  bool soot_drop_seen() const { return soot_drop_seen_; }
  uint32_t reset_ms() const { return reset_ms_; }
  uint32_t soot_drop_ms() const { return soot_drop_ms_; }
 private:
  bool previous_seen_{false}, previous_distance_valid_{false}, peak_valid_{false};
  bool alarm_seen_{false}, reset_seen_{false}, soot_drop_seen_{false}, decline_pending_{false};
  uint32_t previous_ms_{0}, previous_distance_m_{0}, reset_ms_{0}, soot_drop_ms_{0}, decline_ms_{0};
  int32_t peak_calc_cg_{0}, peak_meas_cg_{0};
};

}  // namespace esphome::dpf_log_archive
