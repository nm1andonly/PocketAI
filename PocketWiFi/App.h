#pragma once
#include "Display.h"

namespace pocket {
constexpr size_t blockSamples = 960; // 40 ms at 24 kHz
bool dirty = true, playRequested = false;
uint32_t lastPaint = 0, lastMicBlock = 0, lastAudio = 0, lastText = 0;
size_t queued = 0, shown = 0;
bool cancelPending = false;
Phase lastPhase = Phase::idle;

void stopVoice() {
  playRequested = false;
  if (speakerOn) {
    M5.Speaker.stop();
    M5.Speaker.end();
    speakerOn = false;
    dirty = true;
  }
}

void toggleSound() {
  sound = !sound;
  prefs.putBool("sound",sound);
  if (!sound) {
    stopVoice();
    if (!busy && layout.count) notice = "Answer";
  }
}

void playAvailable() {
  if (!playRequested) return;
  size_t available = api.samples.load() - queued;
  // Prime with 360 ms. The two hardware queue slots always refer to
  // immutable audio, including while the network is filling later blocks.
  if (!speakerOn && !available && !busy) {
    playRequested=false;
    return;
  }
  if (!speakerOn && available && (!busy || available>=8640)) {
    if (!M5.Speaker.begin()) {
      playRequested=false;
      notice="Speaker unavailable";
      dirty=true;
      return;
    }
    M5.Speaker.setVolume(volume*64);
    speakerOn=true;
    notice="AI voice";
    dirty=true;
  }
  if (!speakerOn) return;
  if (available && (available>=4800 || !busy) && M5.Speaker.isPlaying(0)<2) {
    size_t n = available>4800 ? 4800 : available;
    if (M5.Speaker.playRaw(api.speech+queued,n,rate,false,1,0)) {
      queued+=n;
      lastAudio=millis();
    } else {
      stopVoice();
      notice="Audio unavailable";
    }
  } else if (!busy && !available && !M5.Speaker.isPlaying(0) && millis()-lastAudio>90) {
    stopVoice();
    notice = api.clipped ? "Answer shortened" : "Answer";
  }
}

void startRecording() {
  stopVoice();
  M5.Speaker.end();
  if (!M5.Mic.begin()) {
    notice="Microphone unavailable";
    return;
  }
  recorded=0;
  peak=0;
  lastMicBlock=millis();
  recording=true;
}

void finishRecording() {
  uint32_t start=millis();
  while (M5.Mic.isRecording() && millis()-start<800) delay(1);
  bool drained=!M5.Mic.isRecording();
  M5.Mic.end();
  recording=false;
  dirty=true;
  if (!drained || recorded<rate/3 || !connected) {
    notice = !connected ? "Wi-Fi disconnected" : drained ? "Too short. Try again" : "Microphone timeout";
    return;
  }
  layout.clear();
  shown=queued=0;
  api.samples.store(0);
  api.textBytes.store(0);
  api.socket.cancelled.store(false);
  api.request={recorded,language,sound,detailed,saved.apiKey};
  cancelPending=false;
  playRequested=sound;
  busy=true;
  lastPhase=Phase::idle;
  notice="Connecting...";
  api.phase.store(Phase::start);
}

void recordBlock() {
  if (M5.Mic.record(api.recording+recorded,blockSamples,rate)) {
    recorded+=blockSamples;
    lastMicBlock=millis();
    // Sample a completed block, behind the two asynchronous microphone slots.
    if (recorded>=3*blockSamples) {
      int hi=0;
      size_t pos=recorded-3*blockSamples;
      for (size_t i=0;i<blockSamples;i+=6) {
        int v=abs(int(api.recording[pos+i]));
        if (v>hi) hi=v;
      }
      peak=hi>4800 ? 30 : hi/160;
    }
    if (recorded+blockSamples>recordLimit) finishRecording();
  } else if (millis()-lastMicBlock>1800) {
    M5.Mic.end();
    recording=false;
    notice="Microphone timeout";
    dirty=true;
  }
}

void readReply() {
  Phase phase=api.phase.load();
  bool end=phase==Phase::finished || phase==Phase::failed;
  if (lastPhase!=phase) {
    lastPhase=phase;
    if (!cancelPending) {
      if (phase==Phase::connect) notice="Connecting...";
      if (phase==Phase::upload) notice="Sending question...";
      if (phase==Phase::wait) notice="Thinking...";
    }
    dirty=true;
  }
  size_t length=api.textBytes.load();
  if (!cancelPending && length!=shown && (end || !shown || millis()-lastText>=85)) {
    shown=length;
    layout.wrap(api.answer,shown);
    lastText=millis();
    if (!speakerOn && !end) notice="Answering...";
    dirty=true;
  }
  if (!end) return;
  busy=false;
  if (cancelPending || phase==Phase::failed) {
    stopVoice();
    notice = cancelPending ? "Cancelled" : api.socket.error;
  } else if (!speakerOn) {
    notice=api.clipped ? "Answer shortened" : "Answer";
  }
  api.phase.store(Phase::idle);
  dirty=true;
}

void openSetup() {
  stopVoice();
  screen=Screen::opening;
  api.phase.store(Phase::disconnect);
}

void leaveSetup() {
  stopPortal();
  screen=Screen::home;
  connected=false;
  notice = saved.ready() ? "Connecting..." : "Use your phone to set up";
  dirty=true;
}

void tapSettings(int y) {
  if (y<38) toggleSound();
  else if (y<76) {
    volume=volume%3+1;
    prefs.putInt("volume",volume);
    if (speakerOn) M5.Speaker.setVolume(volume*64);
  } else if (y<114) {
    language=(language+1)%3;
    prefs.putUChar("lang",language);
    if (connected && !layout.count) notice=languages[language];
  } else if (y<152) {
    detailed=!detailed;
    prefs.putBool("long",detailed);
  } else if (y<190) screen=Screen::network;
  else screen=Screen::home;
}

void tapNetwork(int y) {
  if (screen==Screen::setup) {
    if (y>=190 && !saving) leaveSetup();
  } else if (screen==Screen::network) {
    if (y>=190) screen=Screen::settings;
    else if (y>=136 && saved.ready()) screen=Screen::confirmErase;
    else if (y>=80 && y<136) openSetup();
  } else if (screen==Screen::confirmErase) {
    if (y>=190) screen=Screen::network;
    else if (y>=136) {
      stopVoice();
      if (prefs.remove("network")) {
        saved = Credentials{};
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(true,true);
        connected=false;
        layout.clear();
        notice="Use your phone to set up";
        api.phase.store(Phase::disconnect);
      } else notice="Could not erase settings";
      screen=Screen::home;
    }
  }
}

void tap(int x,int y) {
  dirty=true;
  if (screen==Screen::settings) { tapSettings(y); return; }
  if (screen!=Screen::home) { tapNetwork(y); return; }
  if (y<41 && !recording) {
    if (x>=90 && x<204) toggleSound();
    else if (!busy) screen=x<90 ? Screen::network : Screen::settings;
    return;
  }
  if (y<190) return;
  if (!connected && !busy && !recording && !layout.count) { openSetup(); return; }
  if (x<58) {
    if (!recording && layout.page>0) --layout.page;
  } else if (x>=263) {
    if (!recording && layout.page+1<layout.pages()) ++layout.page;
  } else if (recording) finishRecording();
  else if (busy) {
    cancelPending=true;
    api.socket.cancelled.store(true);
    stopVoice();
    notice="Cancelling...";
  } else if (speakerOn) {
    stopVoice();
    notice="Answer";
  } else if (!connected) screen=Screen::network;
  else startRecording();
}

void updateWifi() {
  if (screen==Screen::opening) {
    if (api.phase.load()!=Phase::offline) return;
    connected=false;
    if (startPortal()) screen=Screen::setup;
    else { screen=Screen::home; notice="Setup failed. Try again"; }
    dirty=true;
    return;
  }
  if (screen==Screen::setup) {
    bool before=formSent;
    pollSetup();
    if (before!=formSent || (saving && lastPaint<savedAt)) dirty=true;
    if (saving && millis()-savedAt>=1200) leaveSetup();
    else if (!saving && millis()-openedAt>=setupDuration) leaveSetup();
    return;
  }
  if (!saved.ready()) return;
  bool now=WiFi.status()==WL_CONNECTED;
  if (now!=connected) {
    connected=now;
    if (connected) {
      configTime(0,0,"time.google.com","pool.ntp.org","time.cloudflare.com");
      if (!busy && !recording && !speakerOn) notice=layout.count ? "Answer" : languages[language];
    } else {
      joinedAt=millis();
      if (!busy) notice="Reconnecting...";
    }
    dirty=true;
  }
  if (!connected && millis()-joinedAt>22000) {
    if (!busy) notice="Check Wi-Fi name and password";
    WiFi.reconnect();
    joinedAt=millis();
    dirty=true;
  }
}

void fatal(const char* message) {
  M5.Display.fillScreen(black);
  M5.Display.setTextColor(white);
  M5.Display.setTextSize(2);
  M5.Display.setCursor(5,40);
  M5.Display.println(message);
  for (;;) delay(500);
}

void begin() {
  M5.begin();
  M5.Speaker.end();
  M5.Mic.end();
  if (M5.Display.width()!=320) M5.Display.setRotation(1);
  if (!prefs.begin("pocket",false)) fatal("NVS unavailable");
  sound=prefs.getBool("sound",true);
  volume=prefs.getInt("volume",2);
  if (volume<1 || volume>3) volume=2;
  language=prefs.getUChar("lang",0)%3;
  detailed=prefs.getBool("long",false);
  readNetwork();
  previous=(uint16_t*)ps_malloc(320*240*2);
  canvas.setPsram(true);
  canvas.setColorDepth(16);
  if (!previous || !api.allocate() || !canvas.createSprite(320,240))
    fatal("Check PSRAM setting");
  cJSON_Hooks hooks = {
    [](size_t bytes) -> void* { return bytes>=256 ? ps_malloc(bytes) : malloc(bytes); },
    free
  };
  cJSON_InitHooks(&hooks);
  initPortal();
  if (xTaskCreate(networkTask,"realtime",16384,nullptr,1,nullptr)!=pdPASS)
    fatal("Low memory");
  if (saved.ready()) {
    notice="Connecting...";
    joinWifi();
  } else openSetup();
  paint();
}

void tick() {
  M5.update();
  updateWifi();
  if (busy) readReply();
  if (playRequested) playAvailable();
  auto touch=M5.Touch.getDetail();
  if (touch.wasPressed()) tap(touch.x,touch.y);
  if (recording) recordBlock();
  if (dirty || ((recording || (busy && !layout.count)) && millis()-lastPaint>65)) {
    paint();
    lastPaint=millis();
    dirty=false;
  }
  delay(1);
}
} // namespace pocket
