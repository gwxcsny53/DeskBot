#include <Arduino.h>
#include <cerrno>
#include <climits>
#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <SensorQMI8658.hpp>
#include <TouchDrvCSTXXX.hpp>
#include "../voice_buddy/face.h"
#include <mbedtls/platform.h>

#define DESKBOT_R01 1
#define SPK_VOLUME 45
#include "../voice_buddy/audio.h"
#include "voice_r01.h"

SET_LOOP_TASK_STACK_SIZE(16 * 1024);

namespace {
constexpr int panel = 466, faceBottom = 384;
constexpr int sda = 15, scl = 14, touchReset = 40, touchIrq = 11;
constexpr uint16_t buttonColor = 0x19e9, quietColor = 0x9cf3, green = 0x07e0, red = 0xa986;
Arduino_ESP32QSPI bus(12, 38, 4, 5, 6, 7);
Arduino_CO5300 display(&bus, 39, 0, panel, panel, 6, 0, 0, 0);
SensorQMI8658 imu;
TouchDrvCST92xx touch;
face::Anim anim;
face::Tilt tilt;
uint16_t *pixels = nullptr;

enum class Page { Face, Tests, Arm, Online };
enum class Test { None, Mic, Tone, Demo };
Page page = Page::Face;
Test test = Test::None;
bool displayOk = false, imuOk = false, touchOk = false, audioOk = false;
volatile bool touchPending = false;
bool fingerDown = false;
int joy = 0, shifty = 0, sleepy = 0, attentive = 0, unimpressed = 0;
uint32_t touchedAt = 0, lastImu = 0, testAt = 0, micAt = 0, bootId = 0;
uint32_t frames = 0, logAt = 0, fps = 0;
uint32_t toneStartWrites = 0;
unsigned demoPhase = 0;
bool demoArmed = false;
float micPeak = 0;
int oldX0 = 0, oldY0 = 0, oldX1 = 0, oldY1 = 0;
char footer[72] = "";
const char *notice = nullptr;
uint32_t noticeAt = 0;

const char *const testButtons[] = {
  "Mic Level", "Speaker Tone", "Grok Voice", "Offline Demo",
  "Arm Servos", "CH0 Wiggle", "CH1 Wiggle", "Back"
};

int pose(const char *prefix) {
  for (int i = 0; i < NPOSES; ++i) if (!strncmp(POSES[i].name, prefix, strlen(prefix))) return i;
  return 0;
}

void status() {
  const char *motionState = servo::armed.load() ? "armed" : "locked";
  Serial.printf("R01 status boot=%08lx uptime=%lu fps=%lu display=%s imu=%s imu_ms=%lu gaze=%.1f,%.1f touch=%s audio=%s rx=%lu wifi=%s mic_tx=%u config=%u pca=%s servo=%s busy=%u mode=%s voice=%s\n",
    static_cast<unsigned long>(bootId), static_cast<unsigned long>(millis()), static_cast<unsigned long>(fps),
    displayOk ? "ok" : "fail", imuOk ? (millis() - lastImu < 500 ? "ok" : "stale") : "missing",
    static_cast<unsigned long>(lastImu), tilt.ox, tilt.oy, touchOk ? "ok" : "missing", audioOk ? "ok" : "fail",
    static_cast<unsigned long>(audio::inputFrames.load()), WiFi.status() == WL_CONNECTED ? "up" : "off",
    voice::streaming.load(), voice::configured.load(), servo::present.load() ? "present" : "missing",
    motionState, servo::busy.load(), test == Test::Demo ? "demo" : test == Test::Mic ? "mic" : test == Test::Tone ? "tone" : "idle",
    voice::stateName[int(voice::state.load())]);
}

void message(const char *text) {
  notice = text;
  noticeAt = millis();
  Serial.printf("R01: %s\n", text);
}

void centerText(const char *text, int y, uint16_t color, int size = 2) {
  display.setTextSize(size);
  display.setTextColor(color);
  display.setCursor((panel - int(strlen(text)) * 6 * size) / 2, y);
  display.print(text);
}

void button(int x, int y, int w, int h, const char *label, uint16_t color = buttonColor) {
  display.fillRoundRect(x, y, w, h, 10, color);
  display.setTextSize(2);
  display.setTextColor(RGB565_WHITE);
  display.setCursor(x + (w - int(strlen(label)) * 12) / 2, y + (h - 16) / 2);
  display.print(label);
}

bool onlineBusy() { return voice::wanted.load() || voice::active.load(); }

void open(Page next) {
  page = next;
  if (!displayOk) return;
  display.fillScreen(RGB565_BLACK);
  footer[0] = 0;
  oldX0 = oldY0 = oldX1 = oldY1 = 0;
  if (page == Page::Face) return;
  if (page == Page::Tests) {
    centerText("DeskBot Tests", 60, RGB565_WHITE, 3);
    for (unsigned i = 0; i < 8; ++i) {
      button(76 + (i % 2) * 160, 105 + (i / 2) * 63, 154, 52, testButtons[i]);
    }
  } else {
    const bool arm = page == Page::Arm;
    centerText(arm ? "Arm Servos" : "Grok Voice", 108, RGB565_WHITE, 3);
    centerText(arm ? "Check wiring and 5V power." : "Mic audio goes to Grok.", 173, quietColor);
    centerText(arm ? "Clear both servo arms." : "This may incur API charges.", 205, quietColor);
    button(120, 250, 226, 54, arm ? "Confirm Safe" : "Start Online");
    button(153, 321, 160, 50, "Back");
  }
}

void cancel() {
  servo::stop();
  if (onlineBusy()) voice::end();
  audio::toneWanted.store(false);
  audio::flushPlay = true;
  test = Test::None;
  open(Page::Face);
  message("Stopped");
}

bool localAvailable() {
  if (onlineBusy() || test != Test::None) {
    message("A test is already running");
    return false;
  }
  return true;
}

bool tone() {
  if (!audioOk || !audio::inputFrames.load() || onlineBusy()) return false;
  toneStartWrites = audio::toneWrites.load();
  audio::toneWanted.store(true);
  return true;
}

void startTest(Test which) {
  if (!localAvailable()) return;
  if ((which == Test::Mic || which == Test::Tone) && !audioOk) {
    message("Audio unavailable");
    return;
  }
  if (which == Test::Tone && !tone()) { message("Audio unavailable"); return; }
  testAt = millis();
  micAt = 0;
  micPeak = 0;
  demoPhase = 0;
  demoArmed = servo::armed.load();
  test = which;
  open(Page::Face);
  if (which == Test::Demo) Serial.println("demo: listening");
}

void startOnline() {
  if (!localAvailable()) return;
  const char *error = voice::start();
  open(Page::Face);
  if (error) message(error);
}

void runServo(int ch, motion::Action action, int degrees = 0) {
  const char *problem = servo::request(ch, action, degrees);
  message(problem ? problem : "Motion queued");
}

void touchAction(int x, int y) {
  if (y >= faceBottom && x >= 105 && x <= 361 && y < 438) {
    if (page == Page::Face && test == Test::None && !onlineBusy() && !servo::busy.load()) open(Page::Tests);
    else cancel();
    return;
  }
  if (page == Page::Face) {
    if (test == Test::None && !onlineBusy()) {
      touchedAt = millis();
      Serial.println("R01: touch feedback");
    }
    return;
  }
  if (page == Page::Arm || page == Page::Online) {
    if (x >= 120 && x < 346 && y >= 250 && y < 304) {
      if (page == Page::Online) startOnline();
      else {
        const bool allowed = servo::arm();
        open(Page::Tests);
        message(allowed ? "Servos armed for 120s" : "PCA9685 missing or busy");
      }
    } else if (x >= 153 && x < 313 && y >= 321 && y < 371) open(Page::Tests);
    return;
  }
  for (unsigned i = 0; i < 8; ++i) {
    const int left = 76 + (i % 2) * 160, top = 105 + (i / 2) * 63;
    if (x < left || x >= left + 154 || y < top || y >= top + 52) continue;
    switch (i) {
      case 0: startTest(Test::Mic); break;
      case 1: startTest(Test::Tone); break;
      case 2: open(Page::Online); break;
      case 3: startTest(Test::Demo); break;
      case 4: open(Page::Arm); break;
      case 5: runServo(0, motion::Action::Wiggle); break;
      case 6: runServo(1, motion::Action::Wiggle); break;
      case 7: open(Page::Face); break;
    }
    return;
  }
}

void IRAM_ATTR touchInterrupt() { touchPending = true; }

void readTouch() {
  if (!touchOk || !touchPending) return;
  noInterrupts();
  touchPending = false;
  interrupts();
  int16_t x = 0, y = 0;
  const bool pressed = touch.getPoint(&x, &y, 1) > 0;
  if (pressed && !fingerDown) touchAction(x, y);
  fingerDown = pressed;
}

void readImu(uint32_t now) {
  if (!imuOk) return;
  float x, y, z, gx = 0, gy = 0, gz = 0;
  imu.getGyroscope(gx, gy, gz);
  if (!imu.getAccelerometer(x, y, z)) return;
  const float dt = min(0.05f, (now - lastImu) / 1000.f);
  lastImu = now;
  // Same board-to-screen mapping as upstream face_loop.
  tilt.update(-y, x, z, gx, gy, gz, dt);
}

void updateTest(uint32_t now) {
  const uint32_t elapsed = now - testAt;
  switch (test) {
    case Test::None: return;
    case Test::Mic:
      micPeak = max(micPeak, audio::micRms.load());
      if (now - micAt >= 500) {
        micAt = now;
        Serial.printf("mic: rms=%.1f peak=%.1f rx=%lu\n", audio::micRms.load(), micPeak,
                      static_cast<unsigned long>(audio::inputFrames.load()));
      }
      if (elapsed >= 5000) {
        test = Test::None;
        Serial.printf("mic: complete peak=%.1f\n", micPeak);
      }
      return;
    case Test::Tone:
      if ((!audio::toneWanted.load() && elapsed > 350) || elapsed > 1200) {
        test = Test::None;
        const auto writes = audio::toneWrites.load() - toneStartWrites;
        Serial.printf("tone: complete tx_blocks=%lu\n", static_cast<unsigned long>(writes));
        message(writes ? "Speaker Tone complete" : "Speaker TX unavailable");
      }
      return;
    case Test::Demo: break;
  }
  if ((demoArmed && !servo::armed.load()) || elapsed >= 8000) { cancel(); return; }
  if (demoPhase == 0 && elapsed >= 650) {
    demoPhase = 1;
    Serial.println("demo: thinking");
  } else if (demoPhase == 1 && elapsed >= 1300) {
    demoPhase = 2;
    Serial.println("demo: talking CH0");
    tone();
    runServo(0, motion::Action::Wiggle);
  } else if (demoPhase == 2 && elapsed >= 2600 && !servo::busy.load()) {
    demoPhase = 3;
    Serial.println("demo: action CH1");
    tone();
    runServo(1, motion::Action::Wiggle);
  } else if (demoPhase == 3 && elapsed >= 3900 && !servo::busy.load()) {
    demoPhase = 4;
    Serial.println("demo: done");
  } else if (demoPhase == 4 && elapsed >= 4600) {
    test = Test::None;
    Serial.println("demo: idle");
  }
}

void render(uint32_t now) {
  auto state = voice::state.load();
  if (test == Test::Demo) {
    const voice::State stages[] = {voice::State::Listening, voice::State::Thinking,
                                   voice::State::Talking, voice::State::Talking, voice::State::Done};
    state = stages[demoPhase];
  }
  anim.lockPose = -1;
  anim.gazeLock = state != voice::State::Idle;
  anim.tgx = 0;
  anim.tgy = 0;
  anim.eyeScale = 1.f;
  if (state == voice::State::Connecting) anim.lockPose = sleepy;
  else if (state == voice::State::Listening) {
    anim.lockPose = attentive;
    anim.eyeScale = 1.10f;
  } else if (state == voice::State::Thinking) {
    anim.lockPose = shifty;
    anim.tgx = 35;
    anim.tgy = -22;
  } else if (state == voice::State::Talking) anim.lockPose = attentive;
  else if (state == voice::State::Done) anim.lockPose = joy;
  else if (state == voice::State::Error) anim.lockPose = unimpressed;
  else if (touchedAt && now - touchedAt < 900) anim.lockPose = joy;
  const bool fresh = imuOk && now - lastImu < 500;
  anim.fx = fresh ? tilt.ox : 0;
  anim.fy = fresh ? tilt.oy : 0;
  anim.rot = fresh ? tilt.r * 0.0174533f : 0;
  anim.driftScale = fresh ? tilt.driftScale : 1.f;
  face::Eye left, right, mouth;
  face::frame(anim, now, left, right);
  const float amplitude = audio::level;
  const bool showMouth = amplitude > 0.04f && (state == voice::State::Talking || state == voice::State::Done || test == Test::Tone);
  if (showMouth) face::mouth(anim, amplitude, mouth);
  int x0 = panel, y0 = panel, x1 = 0, y1 = 0;
  face::bbox(left, x0, y0, x1, y1);
  face::bbox(right, x0, y0, x1, y1);
  if (showMouth) face::bbox(mouth, x0, y0, x1, y1);
  const int nx0 = x0, ny0 = y0, nx1 = x1, ny1 = y1;
  if (oldX1 > oldX0) {
    x0 = min(x0, oldX0); y0 = min(y0, oldY0);
    x1 = max(x1, oldX1); y1 = max(y1, oldY1);
  }
  x0 = max(0, x0 - 1) & ~1;
  y0 = max(0, y0 - 1) & ~1;
  x1 = min(panel, (x1 + 2) & ~1);
  y1 = min(faceBottom, (y1 + 2) & ~1);
  const int w = x1 - x0, h = y1 - y0;
  if (w > 0 && h > 0) {
    memset(pixels, 0, w * h * sizeof(uint16_t));
    face::fill(left, pixels, w, h, x0, y0, face::WHITE85);
    face::fill(right, pixels, w, h, x0, y0, face::WHITE85);
    if (showMouth) face::fill(mouth, pixels, w, h, x0, y0, face::WHITE85);
    display.draw16bitRGBBitmap(x0, y0, pixels, w, h);
  }
  oldX0 = nx0; oldY0 = ny0; oldX1 = nx1; oldY1 = ny1;
  ++frames;
}

void drawFooter(uint32_t now) {
  char text[sizeof(footer)] = "";
  const bool stopButton = page != Page::Face || onlineBusy() || test != Test::None || servo::busy.load();
  const char *action = stopButton ? "STOP" : "Tests";
  if (onlineBusy() && voice::streaming.load()) action = "STOP / MIC LIVE";
  const char *label = notice && now - noticeAt < 2400 ? notice : "";
  if (!*label && voice::failure.load() != voice::Failure::None) label = voice::errorName[int(voice::failure.load())];
  if (!*label && onlineBusy()) label = voice::stateName[int(voice::state.load())];
  if (test == Test::Mic) snprintf(text, sizeof(text), "Mic %.0f / %.0f|%s", audio::micRms.load(), micPeak, action);
  else if (test == Test::Demo) snprintf(text, sizeof(text), "Demo: %s|%s", demoPhase < 2 ? (demoPhase ? "thinking" : "listening") : demoPhase == 4 ? "done" : "speaking / moving", action);
  else snprintf(text, sizeof(text), "%s|%s", label, action);
  if (!strcmp(text, footer)) return;
  strlcpy(footer, text, sizeof(footer));
  char *split = strchr(text, '|');
  if (split) *split = 0;
  display.fillRect(88, faceBottom, 290, 55, RGB565_BLACK);
  centerText(text, 387, quietColor, 1);
  button(124, 403, 218, 29, action, stopButton ? red : buttonColor);
}

bool arguments(const char *line, const char *name, int *values, size_t count) {
  const size_t prefix = strlen(name);
  if (strncmp(line, name, prefix) || line[prefix] != ' ') return false;
  const char *position = line + prefix;
  for (size_t i = 0; i < count; ++i) {
    if (*position != ' ') return false;
    char *end;
    errno = 0;
    const long value = strtol(position, &end, 10);
    if (end == position || errno || value < INT_MIN || value > INT_MAX) return false;
    values[i] = int(value);
    position = end;
  }
  while (*position == ' ') ++position;
  return *position == 0;
}

void command(char *line) {
  if (!strcmp(line, "status")) status();
  else if (!strcmp(line, "tests")) { if (localAvailable()) open(Page::Tests); }
  else if (!strcmp(line, "back")) {
    if (onlineBusy() || test != Test::None || servo::busy.load()) cancel();
    else open(Page::Face);
  } else if (!strcmp(line, "touch")) touchAction(233, 233);
  else if (!strcmp(line, "mic")) startTest(Test::Mic);
  else if (!strcmp(line, "tone")) startTest(Test::Tone);
  else if (!strcmp(line, "demo")) startTest(Test::Demo);
  else if (!strcmp(line, "stop") || !strcmp(line, "release")) cancel();
  else if (!strcmp(line, "arm confirm")) message(servo::arm() ? "Servos armed for 120s" : "PCA9685 missing or busy");
  else if (!strcmp(line, "online start")) startOnline();
  else if (!strcmp(line, "config clear")) {
    if (onlineBusy()) cancel();
    voice::clear();
    message("configuration cleared");
  } else if (!strncmp(line, "config ", 7)) message(voice::save(line + 7) ? "configuration loaded in RAM" : "configuration rejected");
  else if (!strcmp(line, "selftest")) {
    Serial.printf("R01 selftest motion=%s voice=%s\n", motion::selfTest() ? "pass" : "fail", voice::selfTest() ? "pass" : "fail");
  } else if (!strcmp(line, "selftest link-loss") && !onlineBusy() && test == Test::None && !servo::armed.load()) {
    voice::recover(voice::Failure::Wifi);
    const bool ok = !voice::streaming.load() && !servo::armed.load() &&
                    voice::state.load() == voice::State::Error && voice::retryable(voice::failure.load());
    voice::setState(voice::State::Idle);
    voice::failure.store(voice::Failure::None);
    Serial.printf("R01 simulated link-loss recovery=%s\n", ok ? "pass" : "fail");
  } else if (!strcmp(line, "reboot") && !onlineBusy() && test == Test::None && !servo::armed.load() && !servo::busy.load()) {
    delay(50);
    ESP.restart();
  } else if (!strcmp(line, "help")) {
    Serial.println("status | tests | back | mic | tone | demo | online start | config clear | arm confirm | wiggle CH | center CH | angle CH DEG | cal CH CENTER MIN MAX | stop | release | selftest");
  } else {
    int values[4];
    if (arguments(line, "wiggle", values, 1)) runServo(values[0], motion::Action::Wiggle);
    else if (arguments(line, "center", values, 1)) runServo(values[0], motion::Action::Center);
    else if (arguments(line, "angle", values, 2)) runServo(values[0], motion::Action::Angle, values[1]);
    else if (arguments(line, "cal", values, 4)) {
      message(servo::calibrate(values[0], {values[1], values[2], values[3]}) ? "Calibration applied in RAM" : "Calibration rejected");
    } else if (*line) message("Unknown command; type help");
  }
}

void serialInput() {
  static char line[768];
  static size_t used = 0;
  static bool overflow = false;
  for (int i = 0; i < 256 && Serial.available(); ++i) {
    const int c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (!overflow) command(line);
      else message("Serial command too long");
      memset(line, 0, sizeof(line));
      overflow = false;
      used = 0;
    } else if (used + 1 < sizeof(line)) line[used++] = char(c);
    else overflow = true;
  }
}

void *tlsAlloc(size_t count, size_t size) {
  if (size && count > SIZE_MAX / size) return nullptr;
  if (count * size >= 4096) {
    void *external = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (external) return external;
  }
  return heap_caps_calloc(count, size, MALLOC_CAP_8BIT);
}
}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  bootId = esp_random();
  Serial.printf("R01 boot=%08lx, offline, servos locked\n", static_cast<unsigned long>(bootId));
  if (!servo::begin()) Serial.println("R01: servo task unavailable");
  mbedtls_platform_set_calloc_free(tlsAlloc, heap_caps_free);
  pixels = static_cast<uint16_t *>(ps_malloc(panel * faceBottom * sizeof(uint16_t)));
  displayOk = pixels && display.begin(40000000);
  if (displayOk) {
    display.setBrightness(180);
    display.fillScreen(RGB565_BLACK);
    display.setTextWrap(false);
  } else Serial.println("R01: display init or framebuffer failed");
  face::rng = esp_random();
  joy = pose("joy"); shifty = pose("shifty"); sleepy = pose("sleepy");
  attentive = pose("idle"); unimpressed = pose("unimpressed");
  anim.skipPose = pose("dizzy");
  anim.segStart = millis();
  Wire.begin(sda, scl);
  Wire.setClock(400000);
  audioOk = audio::begin();
  if (audioOk) audioOk = xTaskCreatePinnedToCore(audio::task, "r01-audio", 8192, nullptr, 6, nullptr, 0) == pdPASS;
  imuOk = imu.begin(Wire, QMI8658_L_SLAVE_ADDRESS, sda, scl);
  if (imuOk) {
    imu.configAccelerometer(SensorQMI8658::ACC_RANGE_4G, SensorQMI8658::ACC_ODR_1000Hz, SensorQMI8658::LPF_MODE_0);
    imu.enableAccelerometer();
    imu.configGyroscope(SensorQMI8658::GYR_RANGE_512DPS, SensorQMI8658::GYR_ODR_896_8Hz, SensorQMI8658::LPF_MODE_3);
    imu.enableGyroscope();
  }
  touch.setPins(touchReset, touchIrq);
  touchOk = touch.begin(Wire, CST92XX_SLAVE_ADDRESS, sda, scl);
  if (touchOk) {
    pinMode(touchIrq, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(touchIrq), touchInterrupt, FALLING);
  }
  Wire.setClock(400000);
  if (!voice::begin()) Serial.println("R01: network task unavailable");
  Serial.println("R01 ready; type help");
  logAt = millis();
}

void loop() {
  const uint32_t now = millis();
  serialInput();
  readTouch();
  readImu(now);
  updateTest(now);
  if (displayOk) {
    if (page == Page::Face) render(now);
    drawFooter(now);
  }
  if (now - logAt >= 3000) {
    fps = frames * 1000 / (now - logAt);
    status();
    logAt = now;
    frames = 0;
  }
  const uint32_t elapsed = millis() - now;
  delay(elapsed < 16 ? 16 - elapsed : 1);
}
