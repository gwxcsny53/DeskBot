#pragma once
#include <WiFi.h>
#include <atomic>
#include <time.h>
#include "cJSON.h"
#include "../voice_buddy/ws.h"
#include "../voice_buddy/certs.h"
#include "servo_r01.h"

namespace voice {
enum class State : uint8_t { Idle, Connecting, Listening, Thinking, Talking, Done, Error };
enum class Failure : uint8_t { None, Wifi, Clock, Socket, Auth, Protocol, Memory };
static const char *const stateName[] = {"idle", "connecting", "listening", "thinking", "talking", "done", "error"};
static const char *const errorName[] = {"Ready", "Wi-Fi unavailable", "Time sync failed", "Connection lost", "Grok key / quota rejected", "Grok session rejected", "Memory unavailable"};
constexpr char host[] = "api.grok.com";
constexpr char path[] = "/v1/realtime?model=grok-voice-latest";
constexpr size_t textCap = 64 * 1024;
constexpr size_t audioCap = 16 * 1024;
constexpr uint32_t sessionLimitMs = 90000;
constexpr uint32_t afterReplyMs = 8000;

struct Config { char ssid[33], password[65], key[257]; };
static Config saved{};
static portMUX_TYPE configLock = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> wanted{false}, active{false}, configured{false}, streaming{false};
static std::atomic<State> state{State::Idle};
static std::atomic<Failure> failure{Failure::None};
static TaskHandle_t worker = nullptr;
static WsClient ws;

static const char *field(const cJSON *object, const char *key) {
  return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static void setState(State next) {
  if (state.exchange(next) != next) Serial.printf("voice: %s\n", stateName[int(next)]);
}

static bool save(const char *encoded) {
  if (wanted.load() || active.load()) return false;
  uint8_t decoded[512]{};
  size_t size = 0;
  if (mbedtls_base64_decode(decoded, sizeof(decoded) - 1, &size,
                           reinterpret_cast<const uint8_t *>(encoded), strlen(encoded))) return false;
  cJSON *root = cJSON_ParseWithLengthOpts(reinterpret_cast<char *>(decoded), size + 1, nullptr, true);
  memset(decoded, 0, sizeof(decoded));
  const char *ssid = field(root, "ssid"), *password = field(root, "password"), *key = field(root, "key");
  const bool ok = ssid && *ssid && strlen(ssid) < sizeof(saved.ssid) &&
                  password && strlen(password) < sizeof(saved.password) &&
                  key && *key && strlen(key) < sizeof(saved.key) && strspn(key, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == strlen(key);
  if (ok) {
    portENTER_CRITICAL(&configLock);
    saved = {};
    strlcpy(saved.ssid, ssid, sizeof(saved.ssid));
    strlcpy(saved.password, password, sizeof(saved.password));
    strlcpy(saved.key, key, sizeof(saved.key));
    configured.store(true);
    portEXIT_CRITICAL(&configLock);
  }
  if (key) memset(const_cast<char *>(key), 0, strlen(key));
  if (password) memset(const_cast<char *>(password), 0, strlen(password));
  cJSON_Delete(root);
  return ok;
}

static void clear() {
  portENTER_CRITICAL(&configLock);
  saved = {};
  configured.store(false);
  portEXIT_CRITICAL(&configLock);
}

static const char *start() {
  if (!configured.load()) return "credentials missing";
  if (!worker || !audio::inputFrames.load()) return "audio or network task unavailable";
  if (active.load() || wanted.exchange(true)) return "session busy";
  failure.store(Failure::None);
  xTaskNotifyGive(worker);
  return nullptr;
}

static void capture(bool on) {
  audio::captureMic.store(on);
  audio::uplinkEnabled = on;
  streaming.store(on);
}

static void end() {
  wanted.store(false);
  capture(false);
  audio::flushPlay = true;
  servo::stop();
}

static void recover(Failure problem) {
  capture(false);
  audio::flushPlay = true;
  servo::stop();
  if (problem == Failure::None) return;
  failure.store(problem);
  Serial.printf("voice: %s\n", errorName[int(problem)]);
  setState(State::Error);
}

static constexpr char sessionUpdate[] = R"json(
{"type":"session.update","session":{
 "voice":"eve",
 "instructions":"你是桌面伙伴 DeskBot。默认用简短自然的普通话回答。只有用户明确请求时才调用 move_servo。用 channel 0 或 1。工具返回 queued 仅表示命令已排队。每轮最多请求一次动作。",
 "turn_detection":{"type":"server_vad"},
 "audio":{"input":{"format":{"type":"audio/pcm","rate":16000},"transport":"binary"},
          "output":{"format":{"type":"audio/pcm","rate":16000},"transport":"binary"}},
 "tools":[{"type":"function","name":"move_servo","description":"Move CH0 or CH1 a small amount on explicit request.",
 "parameters":{"type":"object","properties":{
 "channel":{"type":"integer","enum":[0,1]},"action":{"type":"string","enum":["wiggle","center","angle"]},
 "angle_deg":{"type":"integer","minimum":-12,"maximum":12}},"required":["channel","action"]}}]}}
)json";

static bool send(const char *json) { return wanted.load() && ws.sendText(json, strlen(json)); }

static bool parseMove(const char *json, motion::Command &cmd) {
  cJSON *root = json ? cJSON_ParseWithOpts(json, nullptr, true) : nullptr;
  const auto *ch = cJSON_GetObjectItemCaseSensitive(root, "channel");
  const auto *angle = cJSON_GetObjectItemCaseSensitive(root, "angle_deg");
  const char *action = field(root, "action");
  bool valid = cJSON_IsNumber(ch) && (ch->valuedouble == 0 || ch->valuedouble == 1) && action;
  if (valid) {
    cmd = {ch->valueint, motion::Action::Center, 0};
    if (!strcmp(action, "wiggle")) cmd.action = motion::Action::Wiggle;
    else if (!strcmp(action, "angle")) {
      cmd.action = motion::Action::Angle;
      valid = cJSON_IsNumber(angle) && angle->valuedouble == angle->valueint;
      if (valid) cmd.degrees = angle->valueint;
    } else valid = !strcmp(action, "center");
  }
  cJSON_Delete(root);
  return valid && motion::valid(cmd);
}

static bool retryable(Failure f) { return f == Failure::Wifi || f == Failure::Socket || f == Failure::Clock; }

static bool selfTest() {
  motion::Command cmd{};
  return retryable(Failure::Wifi) && retryable(Failure::Socket) && !retryable(Failure::Auth) &&
    parseMove(R"({"channel":1,"action":"angle","angle_deg":8})", cmd) && cmd.channel == 1 && cmd.degrees == 8 &&
    !parseMove(R"({"channel":2,"action":"center"})", cmd) &&
    !parseMove(R"({"channel":0,"action":"angle","angle_deg":999})", cmd) &&
    !parseMove(R"({"channel":0.5,"action":"wiggle"})", cmd);
}

struct Session {
  uint8_t *text;
  uint8_t *pcm;
  size_t textSize = 0;
  uint8_t fragment = 0;
  uint32_t doneAt = 0;
  bool ready = false, speaking = false, responding = false, userTurn = false, acted = false, pendingTool = false;
  Failure issue = Failure::None;

  bool played(const uint8_t *bytes, size_t size) {
    if (!responding || speaking || !wanted.load()) return true;
    if (!size || size % 2 || audio::play.write(bytes, size) != size) return false;
    setState(State::Talking);
    return true;
  }

  bool tool(const cJSON *event) {
    const char *id = field(event, "call_id");
    if (!id || !*id || strlen(id) > 128) return false;
    const char *name = field(event, "name");
    const char *result = "invalid motion";
    motion::Command cmd{};
    if (name && !strcmp(name, "move_servo") && parseMove(field(event, "arguments"), cmd)) {
      if (!userTurn || acted || !wanted.load() || WiFi.status() != WL_CONNECTED) result = "no eligible user turn";
      else {
        acted = true;
        result = servo::request(cmd.channel, cmd.action, cmd.degrees);
        if (!result) result = "queued";
      }
    }
    Serial.printf("voice: servo tool -> %s\n", result);
    cJSON *message = cJSON_CreateObject();
    if (!message) return false;
    cJSON_AddStringToObject(message, "type", "conversation.item.create");
    auto *item = cJSON_AddObjectToObject(message, "item");
    const bool built = item && cJSON_AddStringToObject(item, "type", "function_call_output") &&
                       cJSON_AddStringToObject(item, "call_id", id) && cJSON_AddStringToObject(item, "output", result);
    char *serialized = built ? cJSON_PrintUnformatted(message) : nullptr;
    const bool sent = serialized && send(serialized);
    cJSON_free(serialized);
    cJSON_Delete(message);
    pendingTool |= sent;
    return sent;
  }

  bool event(const cJSON *json) {
    const char *type = field(json, "type");
    if (!type) return false;
    if (!strcmp(type, "session.updated") && !ready) {
      ready = true;
      audio::up.skip(audio::up.used());
      capture(wanted.load());
      setState(State::Listening);
    } else if (!strcmp(type, "input_audio_buffer.speech_started")) {
      speaking = true;
      doneAt = 0;
      userTurn = false;
      acted = false;
      if (responding || audio::playing) {
        audio::flushPlay = true;
        servo::stop();
      }
      setState(State::Listening);
    } else if (!strcmp(type, "input_audio_buffer.speech_stopped")) {
      userTurn = speaking;
      speaking = false;
      setState(State::Thinking);
    } else if (!strcmp(type, "response.created")) {
      responding = true;
      doneAt = 0;
      audio::drainAll = false;
      audio::respStart = true;
      setState(State::Thinking);
    } else if (!strcmp(type, "response.output_audio.delta") || !strcmp(type, "response.audio.delta")) {
      const char *delta = field(json, "delta");
      size_t length = 0;
      if (!delta || mbedtls_base64_decode(pcm, audioCap, &length, reinterpret_cast<const uint8_t *>(delta), strlen(delta))) return false;
      return played(pcm, length);
    } else if (!strcmp(type, "response.function_call_arguments.done")) {
      return tool(json);
    } else if (!strcmp(type, "response.done")) {
      responding = false;
      audio::drainAll = true;
      const char *status = field(cJSON_GetObjectItemCaseSensitive(json, "response"), "status");
      if (status && !strcmp(status, "failed")) { issue = Failure::Protocol; return false; }
      if (status && !strcmp(status, "cancelled")) servo::stop();
      if (pendingTool) {
        pendingTool = false;
        if (!send("{\"type\":\"response.create\"}")) return false;
        setState(State::Thinking);
      } else {
        userTurn = false;
        if (speaking) setState(State::Listening);
        else if (audio::play.used() || audio::playing) setState(State::Talking);
        else {
          doneAt = millis();
          setState(State::Done);
        }
      }
    } else if (!strcmp(type, "error")) {
      issue = Failure::Protocol;
      return false;
    }
    return true;
  }

  bool frame() {
    uint8_t header[2];
    if (!ws.readExact(header, sizeof(header), 1200)) return false;
    const bool fin = header[0] & 0x80;
    const uint8_t opcode = header[0] & 15;
    if ((header[0] & 0x70) || (header[1] & 0x80)) return false;
    size_t length = header[1] & 127;
    if (length >= 126) {
      uint8_t extended[8];
      const size_t width = length == 126 ? 2 : 8;
      if (!ws.readExact(extended, width, 1200)) return false;
      length = 0;
      for (size_t i = 0; i < width; ++i) {
        if (length >= textCap) return false;
        length = (length << 8) | extended[i];
      }
    }
    if (opcode >= 8) {
      uint8_t control[125];
      if (!fin || length > sizeof(control) || !ws.readExact(control, length, 1200)) return false;
      if (opcode == 9) return ws.sendFrame(10, control, length);
      return opcode == 10;
    }
    if (opcode == 0 && !fragment) return false;
    if (opcode != 0) {
      if (fragment || (opcode != 1 && opcode != 2)) return false;
      fragment = opcode;
      textSize = 0;
    }
    if (textSize + length >= textCap || !ws.readExact(text + textSize, length, 1200)) return false;
    textSize += length;
    if (!fin) return true;
    const uint8_t kind = fragment;
    fragment = 0;
    if (kind == 2) return played(text, textSize);
    text[textSize] = 0;
    cJSON *root = cJSON_ParseWithLengthOpts(reinterpret_cast<const char *>(text), textSize + 1, nullptr, true);
    const bool ok = root && event(root);
    cJSON_Delete(root);
    return ok;
  }
};

static Failure waitForWifi(const Config &config) {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  WiFi.begin(config.ssid, config.password);
  uint32_t startMs = millis();
  while (wanted.load() && WiFi.status() != WL_CONNECTED && millis() - startMs < 15000) delay(100);
  if (!wanted.load()) return Failure::None;
  if (WiFi.status() != WL_CONNECTED) return Failure::Wifi;
  if (time(nullptr) < 1700000000) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    startMs = millis();
    while (wanted.load() && time(nullptr) < 1700000000 && millis() - startMs < 12000) delay(100);
  }
  return wanted.load() && time(nullptr) < 1700000000 ? Failure::Clock : Failure::None;
}

static Failure run(const Config &config, uint8_t *text, uint8_t *pcm, uint32_t started) {
  setState(State::Connecting);
  const Failure net = waitForWifi(config);
  if (net != Failure::None || !wanted.load()) return net;
  if (!ws.connect(host, path, config.key, XAI_ROOT_CA)) {
    Serial.printf("voice: TLS/HTTP upgrade failed (HTTP %d)\n", ws.httpStatus);
    if (ws.httpStatus == 401 || ws.httpStatus == 403 || ws.httpStatus == 429) return Failure::Auth;
    return ws.httpStatus >= 400 && ws.httpStatus < 500 ? Failure::Protocol : Failure::Socket;
  }
  if (!send(sessionUpdate)) return Failure::Socket;
  Session session{text, pcm};
  const uint32_t upgradedAt = millis();
  uint8_t uplink[1024];
  while (wanted.load() && millis() - started < sessionLimitMs) {
    if (WiFi.status() != WL_CONNECTED) return Failure::Wifi;
    for (int i = 0; i < 12 && wanted.load() && ws.c.available() >= 2; ++i) {
      if (!session.frame()) return session.issue == Failure::None ? Failure::Socket : session.issue;
    }
    if (!ws.c.connected()) return Failure::Socket;
    if (!session.ready && millis() - upgradedAt > 8000) return Failure::Protocol;
    if (session.ready && wanted.load()) {
      const auto size = audio::up.used();
      if (size > 8192) audio::up.skip((size - 8192) & ~size_t(1));
      if (audio::up.used() >= sizeof(uplink)) {
        audio::up.read(uplink, sizeof(uplink));
        if (wanted.load() && !ws.sendBinary(uplink, sizeof(uplink))) return Failure::Socket;
      }
    }
    if (state.load() == State::Talking && !session.responding && !audio::playing && audio::play.used() == 0) {
      session.doneAt = millis();
      setState(State::Done);
    } else if (state.load() == State::Done && millis() - session.doneAt >= 600) {
      setState(State::Listening);
    }
    if (session.doneAt && millis() - session.doneAt >= afterReplyMs) return Failure::None;
    delay(1);
  }
  return Failure::None;
}

static void task(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (!wanted.load()) continue;
    active.store(true);
    Config config{};
    portENTER_CRITICAL(&configLock);
    config = saved;
    portEXIT_CRITICAL(&configLock);
    auto *text = static_cast<uint8_t *>(ps_malloc(textCap));
    auto *pcm = static_cast<uint8_t *>(ps_malloc(audioCap));
    const uint32_t started = millis();
    Failure problem = text && pcm ? Failure::None : Failure::Memory;
    for (unsigned attempt = 0; wanted.load() && text && pcm && attempt < 3; ++attempt) {
      problem = run(config, text, pcm, started);
      recover(wanted.load() ? problem : Failure::None);
      ws.c.stop();
      ws.open = false;
      WiFi.disconnect(true, false);
      if (!retryable(problem) || attempt == 2 || millis() - started >= sessionLimitMs) break;
      const auto waitStart = millis();
      while (wanted.load() && millis() - waitStart < 1000u * (1u << attempt)) delay(25);
    }
    if (wanted.load() && problem == Failure::Memory) {
      recover(problem);
    }
    free(text);
    free(pcm);
    memset(&config, 0, sizeof(config));
    wanted.store(false);
    active.store(false);
    setState(State::Idle);
  }
}

static bool begin() {
  return xTaskCreatePinnedToCore(task, "r01-voice", 16384, nullptr, 3, &worker, 1) == pdPASS;
}
}
