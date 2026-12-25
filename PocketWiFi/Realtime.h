#pragma once
#include "Socket.h"
#include <WiFi.h>
#include <cJSON.h>
#include <ctime>

namespace pocket {
constexpr size_t rate = 24000;
constexpr size_t recordLimit = 15 * rate;
constexpr size_t voiceLimit = 75 * rate;
constexpr size_t textLimit = 8192;
constexpr char realtimeModel[] = "gpt-realtime-2.1-mini";
constexpr const char* languages[] = {"Russian", "English", "German"};
constexpr const char* codes[] = {"RU", "EN", "DE"};

enum class Phase { idle, start, connect, upload, wait, finished, failed, disconnect, offline };
struct Request {
  size_t samples = 0;
  uint8_t language = 0;
  bool sound = true;
  bool detailed = false;
  const char* key = nullptr;
};

// The UI owns the microphone and speaker. The worker owns TLS and appends to
// two fixed buffers. Publishing a new length makes the completed prefix readable.
struct Exchange {
  Socket socket;
  Request request;
  int16_t* recording = nullptr;
  int16_t* speech = nullptr;
  char* answer = nullptr;
  std::atomic<size_t> textBytes{0}, samples{0};
  std::atomic<Phase> phase{Phase::idle};
  bool clipped = false;
  int turns = 0;
  uint32_t lastTurn = 0;

  bool allocate() {
    recording = (int16_t*)ps_malloc(recordLimit * sizeof(int16_t));
    speech = (int16_t*)ps_malloc(voiceLimit * sizeof(int16_t));
    answer = (char*)ps_malloc(textLimit + 1);
    return recording && speech && answer && socket.allocate();
  }

  static const char* field(const cJSON *obj, const char* name) {
    const char* s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj,name));
    return s ? s : "";
  }

  bool apiError(const cJSON *reason) {
    const char* code = field(reason,"code");
    const char* type = field(reason,"type");
    if (strstr(code,"quota") || strstr(code,"balance") || strstr(type,"quota"))
      return socket.fail("API credit exhausted");
    if (strstr(code,"rate_limit") || strstr(type,"rate_limit"))
      return socket.fail("API rate limit. Try later");
    if (strstr(code,"key") || strstr(type,"auth")) return socket.fail("Check OpenAI key");
    if (strstr(code,"model") || strstr(code,"permission")) return socket.fail("Model access denied");
    if (strstr(code,"buffer")) return socket.fail("Try a longer question");
    return socket.fail("Realtime API error");
  }

  void appendText(const char* text) {
    size_t at = textBytes.load();
    size_t n = strlen(text);
    if (n > textLimit - at) {
      n = textLimit - at;
      while (n && (uint8_t(text[n]) & 0xc0) == 0x80) --n;
      clipped = true;
    }
    memcpy(answer+at, text, n);
    textBytes.store(at+n);
  }

  bool appendAudio(const char* b64) {
    size_t at = samples.load(), bytes = 0;
    if (at >= voiceLimit) { clipped = true; return true; }
    int result = mbedtls_base64_decode((uint8_t*)(speech+at), 2*(voiceLimit-at),
                                       &bytes, (const uint8_t*)b64, strlen(b64));
    if (result == MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) {
      clipped = true;
      return true;
    }
    if (result || bytes%2) return socket.fail("Invalid audio data");
    samples.store(at+bytes/2);
    return true;
  }

  bool handleEvent(const cJSON* doc, const char* until, bool& done) {
    const char* kind = field(doc,"type");
    if (!strcmp(kind,"error")) return apiError(cJSON_GetObjectItemCaseSensitive(doc,"error"));
    if (!strcmp(kind,"response.output_audio.delta")) {
      return !request.sound || appendAudio(field(doc,"delta"));
    }
    if (!strcmp(kind,"response.output_audio_transcript.delta") ||
        !strcmp(kind,"response.output_text.delta")) appendText(field(doc,"delta"));
    if (!strcmp(kind,"response.output_audio_transcript.done") && !textBytes)
      appendText(field(doc,"transcript"));
    if (!strcmp(kind,"response.output_text.done") && !textBytes)
      appendText(field(doc,"text"));
    if (!strcmp(kind,"response.done")) {
      auto response = cJSON_GetObjectItemCaseSensitive(doc,"response");
      if (strcmp(field(response,"status"),"completed")) {
        auto details = cJSON_GetObjectItemCaseSensitive(response,"status_details");
        return apiError(cJSON_GetObjectItemCaseSensitive(details,"error"));
      }
      if (!textBytes) {
        auto output = cJSON_GetObjectItemCaseSensitive(response,"output");
        cJSON* item;
        cJSON_ArrayForEach(item, output) {
          auto content = cJSON_GetObjectItemCaseSensitive(item,"content");
          cJSON* part;
          cJSON_ArrayForEach(part, content) {
            appendText(field(part,"transcript"));
            appendText(field(part,"text"));
          }
        }
      }
      if (!textBytes && !samples) return socket.fail("No reply. Try again");
    }
    done = !strcmp(kind,until);
    return true;
  }

  bool waitUntil(const char* until, uint32_t maxMs) {
    socket.timeout(maxMs);
    bool done = false;
    while (!done) {
      if (!socket.receive()) return false;
      if (!socket.event[0]) continue;
      cJSON* doc = cJSON_Parse(socket.event);
      if (!doc) return socket.fail("Invalid API message");
      bool ok = handleEvent(doc,until,done);
      cJSON_Delete(doc);
      if (!ok) return false;
    }
    return true;
  }

  void disconnect() {
    socket.close();
    turns = 0;
  }

  bool openSession() {
    if (turns >= 5 || millis()-lastTurn > 120000 || !socket.active()) disconnect();
    if (turns) return true;
    if (!socket.connectToAPI(request.key,realtimeModel)) return false;
    if (!waitUntil("session.created",15000)) return false;
    const char *settings = R"json({
      "type":"session.update","session":{"type":"realtime","audio":{
        "input":{"format":{"type":"audio/pcm","rate":24000},"turn_detection":null},
        "output":{"format":{"type":"audio/pcm","rate":24000},"voice":"marin"}
      }}
    })json";
    return socket.send(settings) && waitUntil("session.updated",15000);
  }

  bool sendQuestion() {
    constexpr char prefix[] = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
    const uint8_t* pcm = (const uint8_t*)recording;
    size_t remaining = request.samples * 2;
    socket.timeout(45000);
    while (remaining) {
      size_t len = remaining > 11520 ? 11520 : remaining;
      char *out = socket.event;
      strcpy(out,prefix);
      size_t encoded = 0;
      if (mbedtls_base64_encode((uint8_t*)out+sizeof(prefix)-1,15361,&encoded,pcm,len))
        return socket.fail("Audio encoding failed");
      strcpy(out+sizeof(prefix)-1+encoded,"\"}");
      if (!socket.send(out)) return false;
      remaining -= len;
      pcm += len;
    }
    if (!socket.send("{\"type\":\"input_audio_buffer.commit\"}")) return false;

    char reply[640];
    snprintf(reply,sizeof(reply),
      "{\"type\":\"response.create\",\"response\":{\"output_modalities\":[\"%s\"],"
      "\"instructions\":\"Answer the last spoken question in %s, regardless of input language. "
      "Use at most %d words. Start with the answer. No Markdown, emojis, or introductions. "
      "Use plain text suitable for a small screen. If the recording is unclear ask for a repeat.\"}}",
      request.sound ? "audio" : "text",
      request.language==2 ? "German at CEFR B1 to B2 level" : languages[request.language],
      request.detailed ? 90 : 35);
    return socket.send(reply);
  }

  bool run() {
    phase.store(Phase::connect);
    socket.error = nullptr;
    clipped = false;
    if (WiFi.status()!=WL_CONNECTED) return socket.fail("Wi-Fi disconnected");
    uint32_t start = millis();
    while (time(nullptr) < 1735689600) {
      if (socket.cancelled || millis()-start>14000) return socket.fail("Clock sync failed. Retry");
      delay(50);
    }
    if (!openSession()) return false;
    phase.store(Phase::upload);
    if (!sendQuestion()) return false;
    phase.store(Phase::wait);
    if (!waitUntil("response.done",110000)) return false;
    ++turns;
    lastTurn = millis();
    return true;
  }

  void work() {
    for (;;) {
      Phase job = phase.load();
      if (job==Phase::start) {
        bool ok = run();
        if (!ok || socket.cancelled) {
          disconnect();
          if (socket.cancelled) socket.error = "Cancelled";
          else if (!socket.error) socket.error = "Connection lost. Try again";
          phase.store(Phase::failed);
        } else phase.store(Phase::finished);
      } else if (job==Phase::disconnect) {
        disconnect();
        phase.store(Phase::offline);
      } else if (job==Phase::idle && turns) {
        if (WiFi.status()!=WL_CONNECTED || millis()-lastTurn>120000 || !socket.active()) {
          disconnect();
        } else if (socket.hasData()) {
          socket.timeout(3000);
          if (!socket.receive() || strstr(socket.event,"\"error\"")) disconnect();
        }
      }
      delay(10);
    }
  }
};

Exchange api;
void networkTask(void*) { api.work(); }
} // namespace pocket
