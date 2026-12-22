#pragma once
#include <stdint.h>

namespace motion {
enum class Action : uint8_t { Wiggle, Center, Angle };
struct Axis { int center, min, max; };
struct Command { int channel; Action action; int degrees; };

constexpr Axis defaults[2] = {{1500, 1380, 1620}, {1500, 1380, 1620}};
constexpr int maxDegrees = 12;
constexpr int stepUs = 10;
constexpr uint32_t stepMs = 20;

inline bool valid(const Command &c) {
  return c.channel >= 0 && c.channel < 2 && c.degrees >= -maxDegrees && c.degrees <= maxDegrees &&
         (c.action == Action::Wiggle || c.action == Action::Center || c.action == Action::Angle);
}

inline bool validAxis(Axis a) {
  return a.min >= 1350 && a.max <= 1650 && a.center >= 1450 && a.center <= 1550 &&
         a.min < a.center && a.center < a.max;
}

inline int pulse(Axis a, int degrees) {
  int us = a.center + 10 * degrees;
  return us < a.min ? a.min : us > a.max ? a.max : us;
}

struct Plan {
  Axis axis{};
  Action action{};
  int requested = 0;
  int phase = 0;
  int position = 0;
  uint32_t next = 0;
  bool active = false;
  bool first = true;

  void start(Axis a, const Command &c, uint32_t now) {
    *this = Plan{};
    axis = a;
    action = c.action;
    requested = c.degrees;
    position = axis.center;
    active = true;
    next = now;
  }

  // -1 means no write, 0 means full-off. Wrap-safe for millis().
  int tick(uint32_t now) {
    if (!active || int32_t(now - next) < 0) return -1;
    if (first) {
      first = false;
      next = now + 350;
      return position;
    }
    const int swing[] = {8, -8, 0};
    const int count = action == Action::Wiggle ? 3 : action == Action::Angle ? 2 : 0;
    if (phase == count) {
      active = false;
      return 0;
    }
    const int degrees = action == Action::Wiggle ? swing[phase] : phase == 0 ? requested : 0;
    const int target = pulse(axis, degrees);
    const int delta = target - position;
    position += delta > stepUs ? stepUs : delta < -stepUs ? -stepUs : delta;
    next = now + stepMs;
    if (position == target) {
      ++phase;
      next = now + 200;
    }
    return position;
  }

  void stop() { active = false; }
};

inline bool selfTest() {
  if (valid({2, Action::Center, 0}) || valid({0, Action::Angle, 999}) ||
      validAxis({1500, 1000, 2000}) || pulse({1510, 1480, 1560}, 12) != 1560) return false;
  Plan plan;
  const uint32_t start = 0xfffffff0;
  plan.start(defaults[1], {1, Action::Wiggle, 0}, start);
  int last = plan.tick(start);
  if (last != 1500 || plan.tick(start + 1) != -1) return false;
  bool upper = false, lower = false, released = false;
  for (uint32_t elapsed = 20; elapsed < 3000; elapsed += 20) {
    const int us = plan.tick(start + elapsed);
    if (us == -1) continue;
    if (us == 0) { released = last == 1500; break; }
    if (us < defaults[1].min || us > defaults[1].max || us - last > stepUs || last - us > stepUs) return false;
    upper |= us > 1500;
    lower |= us < 1500;
    last = us;
  }
  plan.start(defaults[0], {0, Action::Angle, -12}, 0);
  if (plan.tick(0) != 1500) return false;
  plan.stop();
  return upper && lower && released && plan.tick(1000) == -1;
}
}
