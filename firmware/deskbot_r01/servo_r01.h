#pragma once
#include <Wire.h>
#include <atomic>
#include "motion.h"

// PCA9685 register signature, 50 Hz prescale and conversion derived from upstream servo.h.
namespace servo {
constexpr uint8_t address = 0x40;
constexpr uint8_t sda = 18, scl = 16;
constexpr uint32_t armMs = 120000;
static std::atomic<bool> present{false}, armed{false}, busy{false}, stopPending{false};
static std::atomic<uint32_t> armedAt{0};
static TaskHandle_t worker = nullptr;
static portMUX_TYPE control = portMUX_INITIALIZER_UNLOCKED;
static motion::Command pending{};
static bool queued = false;
static motion::Axis axis[2] = {motion::defaults[0], motion::defaults[1]};
static motion::Plan plan;
static int channel = 0;

static bool write(uint8_t reg, const uint8_t *data, size_t count) {
  Wire1.beginTransmission(address);
  Wire1.write(reg);
  Wire1.write(data, count);
  return Wire1.endTransmission() == 0;
}

static bool writeByte(uint8_t reg, uint8_t value) { return write(reg, &value, 1); }

static int read(uint8_t reg) {
  Wire1.beginTransmission(address);
  Wire1.write(reg);
  if (Wire1.endTransmission(false) || Wire1.requestFrom(address, uint8_t(1)) != 1) return -1;
  return Wire1.read();
}

static bool identify() { return read(0x02) == 0xe2 && read(0x05) == 0xe0; }

static bool emit(int ch, int us) {
  const uint16_t ticks = us ? (uint32_t(us) * 4096 + 9994) / 19988 : 0x1000;
  const uint8_t bytes[] = {0, 0, uint8_t(ticks), uint8_t(ticks >> 8)};
  return write(uint8_t(0x06 + 4 * ch), bytes, sizeof(bytes));
}

static bool off() {
  // Single-register writes work even if the PCA9685 retained a different MODE1.
  const bool first = writeByte(0x09, 0x10);
  const bool second = writeByte(0x0d, 0x10);
  return first && second;
}

static bool initialize() {
  if (!off()) return false;
  if (!writeByte(0x00, 0x30) || !writeByte(0xfe, 121) || !writeByte(0x01, 0x04) ||
      !writeByte(0x00, 0x20)) return false;
  delay(1);
  return read(0xfe) == 121;
}

static void stop() {
  portENTER_CRITICAL(&control);
  armed.store(false);
  queued = false;
  stopPending.store(true);
  portEXIT_CRITICAL(&control);
  if (worker) xTaskNotifyGive(worker);
}

static bool arm() {
  portENTER_CRITICAL(&control);
  const bool allowed = present.load() && !stopPending.load() && !busy.load();
  if (allowed) {
    armedAt.store(millis());
    armed.store(true);
  }
  portEXIT_CRITICAL(&control);
  return allowed;
}

static bool calibrate(int ch, motion::Axis a) {
  if (ch < 0 || ch > 1 || !motion::validAxis(a)) return false;
  portENTER_CRITICAL(&control);
  const bool allowed = !armed.load() && !busy.load();
  if (allowed) axis[ch] = a;
  portEXIT_CRITICAL(&control);
  return allowed;
}

static const char *request(int ch, motion::Action action, int degrees = 0) {
  const motion::Command command{ch, action, degrees};
  if (!motion::valid(command)) return "range rejected";
  if (!present.load()) {
    Serial.printf("servo: preview CH%d action=%d offset=%d; PCA9685 missing\n", ch, int(action), degrees);
    return "PCA9685 missing (preview)";
  }
  portENTER_CRITICAL(&control);
  const bool enabled = armed.load() && !stopPending.load();
  const bool accepted = enabled && !busy.load();
  if (accepted) {
    pending = command;
    queued = true;
    busy.store(true);
  }
  portEXIT_CRITICAL(&control);
  if (!enabled) return "servo locked (arm first)";
  if (!accepted) return "servo busy";
  xTaskNotifyGive(worker);
  return nullptr;
}

static void fault() {
  const bool released = off();
  stop();
  present.store(false);
  Serial.println(released ? "servo: I2C fault; outputs released" : "servo: I2C fault; cut V+ if moving");
}

static void task(void *) {
  if (Wire1.begin(sda, scl, 100000)) {
    Wire1.setTimeOut(12);
    present.store(identify() && off());
  }
  Serial.printf("servo: Wire1 SDA=%u SCL=%u PCA9685 0x40 %s; locked\n",
                sda, scl, present.load() ? "present" : "missing");
  for (;;) {
    if (armed.load() && millis() - armedAt.load() >= armMs) stop();
    if (stopPending.load()) {
      plan.stop();
      const bool released = !present.load() || off();
      if (!released) present.store(false);
      busy.store(false);
      stopPending.store(false);
      Serial.printf("servo: stopped; locked; %s\n", released ? "no active output" : "I2C failed, cut V+");
    }
    portENTER_CRITICAL(&control);
    const bool ready = queued;
    const auto cmd = pending;
    queued = false;
    portEXIT_CRITICAL(&control);
    if (ready) {
      channel = cmd.channel;
      if (armed.load() && initialize()) {
        portENTER_CRITICAL(&control);
        const auto a = axis[channel];
        portEXIT_CRITICAL(&control);
        plan.start(a, cmd, millis());
        Serial.printf("servo: CH%d motion started\n", channel);
      } else if (armed.load()) {
        fault();
      } else {
        busy.store(false);
      }
    }
    if (armed.load() && !stopPending.load()) {
      const int us = plan.tick(millis());
      if (us >= 0) {
        if (!emit(channel, us)) fault();
        else if (us == 0) {
          busy.store(false);
          Serial.printf("servo: CH%d complete; released\n", channel);
        }
      }
    }
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
  }
}

static bool begin() {
  return xTaskCreatePinnedToCore(task, "r01-pca", 4096, nullptr, 2, &worker, 0) == pdPASS;
}
}
