#pragma once
#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <esp_system.h>
#include <atomic>
#include "Trust.h"

namespace pocket {
// One secure WebSocket, owned exclusively by the network task. Buffers are
// allocated once in PSRAM so audio frames don't fragment internal memory.
class Socket {
  static constexpr size_t maxEvent = 256 * 1024;
  static constexpr size_t maxSend = 16384;
  WiFiClientSecure tls;
  uint8_t* output = nullptr;
  uint32_t deadline = 0;
  bool opened = false;

  bool valid() const {
    if (cancelled.load()) return false;
    return int32_t(deadline - millis()) > 0;
  }

  bool readExact(uint8_t *out, size_t len) {
    while (len && valid()) {
      int ready = tls.available();
      if (ready <= 0) {
        if (!tls.connected()) return false;
        delay(2);
        continue;
      }
      size_t want = len < size_t(ready) ? len : size_t(ready);
      int n = tls.read(out, want);
      if (n <= 0) return false;
      len -= n;
      out += n;
    }
    return len == 0;
  }

  bool writeAll(const uint8_t *data, size_t len) {
    while (len && valid()) {
      size_t n = tls.write(data, len > 8192 ? 8192 : len);
      if (!n) return false;
      data += n;
      len -= n;
    }
    return len == 0;
  }

  bool line(String& value) {
    value = "";
    uint8_t ch;
    while (value.length() < 2048 && readExact(&ch, 1)) {
      if (ch == '\n') return true;
      if (ch != '\r') value += char(ch);
    }
    return false;
  }

  bool frame(uint8_t opcode, const uint8_t *data, size_t len) {
    if (len > maxSend) return false;
    output[0] = 0x80 | opcode;
    size_t pos = 2;
    if (len < 126) output[1] = 0x80 | len;
    else {
      output[1] = 0x80 | 126;
      output[pos++] = len >> 8;
      output[pos++] = len & 255;
    }
    uint8_t* mask = output + pos;
    esp_fill_random(mask, 4);
    pos += 4;
    for (size_t i = 0; i < len; ++i) output[pos+i] = data[i] ^ mask[i%4];
    return writeAll(output, pos + len);
  }

public:
  char* event = nullptr;
  std::atomic<bool> cancelled{false};
  const char* error = nullptr;

  bool allocate() {
    event = static_cast<char*>(ps_malloc(maxEvent + 1));
    output = static_cast<uint8_t*>(ps_malloc(maxSend + 8));
    return event && output;
  }

  void timeout(uint32_t ms) { deadline = millis() + ms; }
  bool active() { return opened && (tls.available() || tls.connected()); }
  bool hasData() { return opened && tls.available() > 0; }

  void close() {
    opened = false;
    tls.stop();
  }

  bool fail(const char* reason) {
    error = reason;
    return false;
  }

  bool connectToAPI(const char *apiKey, const char *model) {
    close();
    timeout(26000);
    tls.setCACert(roots);
    tls.setHandshakeTimeout(12);
    if (!tls.connect("api.openai.com", 443, 10500))
      return fail("TLS failed. Check Wi-Fi / clock");
    uint8_t nonce[16], encoded[25] = {}, hash[20], accept[29] = {};
    size_t size;
    esp_fill_random(nonce, sizeof(nonce));
    if (mbedtls_base64_encode(encoded, sizeof(encoded), &size, nonce, sizeof(nonce)))
      return fail("Handshake failed");
    String challenge = (const char*)encoded;
    challenge += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    if (mbedtls_sha1((const uint8_t*)challenge.c_str(), challenge.length(), hash) ||
        mbedtls_base64_encode(accept, sizeof(accept), &size, hash, sizeof(hash)))
      return fail("Handshake failed");

    String headers = "GET /v1/realtime?model=";
    headers += model;
    headers += " HTTP/1.1\r\nHost: api.openai.com\r\nUpgrade: websocket\r\n"
               "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ";
    headers += (const char*)encoded;
    headers += "\r\nAuthorization: Bearer ";
    headers += apiKey;
    headers += "\r\n\r\n";
    if (!writeAll((const uint8_t*)headers.c_str(), headers.length())) return false;
    String s;
    if (!line(s)) return false;
    int status = s.substring(s.indexOf(' ')+1).toInt();
    if (status == 401) return fail("401 - Check OpenAI key");
    if (status == 403) return fail("403 - API access denied");
    if (status == 429) return fail("429 - API quota / rate limit");
    if (status == 400 || status == 404) return fail("Check Realtime API access");
    if (status != 101) return fail("API unavailable. Try again");
    bool verified = false, upgraded = false;
    for (int h=0; h<80; ++h) {
      if (!line(s)) return false;
      if (s.length()==0) {
        opened = upgraded && verified;
        return opened || fail("Invalid WebSocket reply");
      }
      int sep = s.indexOf(':');
      if (sep <= 0) continue;
      String name = s.substring(0, sep);
      String value = s.substring(sep+1);
      value.trim();
      if (name.equalsIgnoreCase("Sec-WebSocket-Accept")) verified = value == (const char*)accept;
      if (name.equalsIgnoreCase("Upgrade")) upgraded = value.equalsIgnoreCase("websocket");
    }
    return false;
  }

  bool send(const char *message) {
    return frame(1, (const uint8_t*)message, strlen(message));
  }

  // Reassemble fragmented text frames. Control frames may interrupt a message.
  // For a standalone ping or pong return an empty event to the idle loop.
  bool receive() {
    size_t used = 0;
    bool fragmented = false;
    while (valid()) {
      uint8_t header[2];
      if (!readExact(header, 2)) return false;
      bool finalPart = header[0] & 0x80;
      uint8_t op = header[0] & 15;
      if ((header[0] & 0x70) || (header[1] & 0x80)) return false;
      uint64_t len = header[1] & 127;
      if (len >= 126) {
        size_t n = len == 126 ? 2 : 8;
        uint8_t extended[8];
        if (!readExact(extended,n)) return false;
        len = 0;
        for (size_t i=0; i<n; ++i) len = (len << 8) | extended[i];
      }
      if (op >= 8) {
        uint8_t control[125];
        if (!finalPart || len>125 || !readExact(control,len)) return false;
        if (op == 8) return false;
        if (op == 9 && !frame(10, control, len)) return false;
        if (op != 9 && op != 10) return false;
        if (fragmented) continue;
        event[0] = '\0';
        return true;
      }
      if (op != (fragmented ? 0 : 1)) return false;
      if (len > maxEvent - used) return fail("API message too large");
      if (!readExact((uint8_t*)event+used,len)) return false;
      used += len;
      if (finalPart) {
        event[used] = '\0';
        return true;
      }
      fragmented = true;
    }
    return false;
  }
};
} // namespace pocket
