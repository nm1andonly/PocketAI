#pragma once
#include <Preferences.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <WiFi.h>
#include <esp_system.h>

namespace pocket {
struct Credentials {
  char ssid[33] = {};
  char password[65] = {};
  char apiKey[513] = {};
  bool ready() const { return ssid[0] && apiKey[0]; }
};

Preferences prefs;
Credentials saved;
WebServer redirector(80), portal(8080);
DNSServer dns;
const char* setupUrl = "http://192.168.4.1:8080/";
bool formSent = false;
String hotspot, passcode, token;
uint32_t openedAt = 0, savedAt = 0, joinedAt = 0;
bool saving = false;
constexpr uint32_t setupDuration = 10 * 60 * 1000;

void joinWifi() {
  if (!saved.ready()) {
    WiFi.mode(WIFI_OFF);
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(saved.ssid,saved.password);
  joinedAt = millis();
}

void readNetwork() {
  // The whole configuration is one NVS record. An interrupted update can
  // never mix a new SSID and a previous password.
  if (prefs.getBytesLength("network")==sizeof(saved)) {
    prefs.getBytes("network",&saved,sizeof(saved));
    saved.ssid[32] = saved.password[64] = saved.apiKey[512] = 0;
  }
}

constexpr char form[] = R"html(<!doctype html><html lang="ru">
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Настройка M5</title>
<style>
*{box-sizing:border-box}body{font:16px/1.45 system-ui;background:#080808;color:#fff;
margin:32px auto;padding:0 22px;max-width:430px}h1{font-size:28px;letter-spacing:-1px}
input,button{display:block;width:100%;font:inherit;border-radius:13px;padding:13px}
input{border:1px solid #555;background:#181818;color:white;margin:6px 0 19px}
button{background:white;color:black;border:0;font-weight:700;margin-top:26px}
p{color:#ccc;font-size:14px}</style>
<h1>Настройка M5</h1>
<p>Введи данные домашней сети 2,4 ГГц. М5 сохранит их и ключ в своей памяти.</p>
<form method="post" action="/save" autocomplete="off">
<input type="hidden" name="token" value="@TOKEN@">
<label>Название сети Wi-Fi
<input required name="ssid" maxlength="32" spellcheck="false" autocapitalize="none"></label>
<label>Пароль Wi-Fi
<input type="password" name="password" maxlength="64" autocomplete="new-password"></label>
<label>Ключ OpenAI API
<input name="apikey" type="password" maxlength="512" placeholder="sk-..." autocomplete="new-password" @REQUIRED@></label>
<p>@HELP@</p>
<button type="submit">Сохранить на M5</button>
</form></html>)html";

void formPage() {
  if (portal.hostHeader()!="192.168.4.1:8080" && portal.hostHeader()!="192.168.4.1") {
    portal.sendHeader("Location",setupUrl);
    portal.send(302,"text/plain","Open M5 setup");
    return;
  }
  String html(form);
  html.replace("@TOKEN@",token);
  html.replace("@REQUIRED@",saved.ready() ? "" : "required");
  html.replace("@HELP@",saved.ready() ? "Оставь поле ключа пустым, чтобы сохранить прежний ключ." :
    "Вставь ключ, у которого есть доступ к OpenAI Realtime API.");
  portal.sendHeader("Cache-Control","no-store");
  portal.sendHeader("X-Frame-Options","DENY");
  portal.send(200,"text/html; charset=utf-8",html);
  formSent = true;
}

int saveNetwork(const String& ssid,const String& password,String key) {
  if (saving) return 409;
  key.trim();
  if (!key.length()) key = saved.apiKey;
  bool keyOK = key.startsWith("sk-") && key.length()>=20 && key.length()<=512;
  for (size_t i=0; i<key.length(); ++i)
    if (uint8_t(key[i])<33 || uint8_t(key[i])>126) keyOK = false;
  if (!ssid.length() || ssid.length()>32 || password.length()>64 ||
      (password.length() && password.length()<8) || !keyOK) {
    return 400;
  }
  Credentials next;
  ssid.toCharArray(next.ssid,sizeof(next.ssid));
  password.toCharArray(next.password,sizeof(next.password));
  key.toCharArray(next.apiKey,sizeof(next.apiKey));
  if (prefs.putBytes("network",&next,sizeof(next))!=sizeof(next)) {
    return 500;
  }
  saved = next;
  savedAt = millis();
  saving = true;
  return 200;
}

void saveForm() {
  portal.sendHeader("Cache-Control","no-store");
  if (!token.length() || portal.arg("token")!=token) {
    portal.send(403,"text/plain","Open the setup page again.");
    return;
  }
  int status=saveNetwork(portal.arg("ssid"),portal.arg("password"),portal.arg("apikey"));
  const char* message = status==200 ? "Сохранено. M5 подключается к Wi-Fi." :
    status==400 ? "Проверь название сети, пароль и ключ sk-… Вернись на предыдущую страницу." :
                  "Ошибка записи. Открой настройку заново.";
  portal.send(status,"text/plain; charset=utf-8",message);
}

// USB is accepted only while the device shows its setup screen. The host
// checks the board's response before transmitting any configuration.
char usbLine[700];
size_t usbUsed = 0;
void pollSetup() {
  dns.processNextRequest();
  redirector.handleClient();
  portal.handleClient();
  for (int i=0; i<128 && Serial.available(); ++i) {
    int value=Serial.read();
    if (value<0) break;
    if (value!='\n') {
      if (usbUsed<sizeof(usbLine)-1) usbLine[usbUsed++]=char(value);
      continue;
    }
    usbLine[usbUsed]=0;
    if (!strcmp(usbLine,"M5SETUP?")) Serial.println("M5SETUP READY 1");
    if (!strncmp(usbLine,"M5SAVE\t",7)) {
      char* name=usbLine+7;
      char* password=strchr(name,'\t');
      char* key=password ? strchr(password+1,'\t') : nullptr;
      int status=400;
      if (password && key) {
        *password++=0;
        *key++=0;
        status=saveNetwork(name,password,key);
      }
      Serial.printf("M5SETUP %d\n",status);
    }
    memset(usbLine,0,sizeof(usbLine));
    usbUsed=0;
  }
}

void initPortal() {
  WiFi.persistent(false);
  Serial.setRxBufferSize(1024);
  Serial.begin(115200);
  redirector.onNotFound([]() {
    redirector.sendHeader("Location",setupUrl);
    redirector.sendHeader("Cache-Control","no-store");
    redirector.send(302,"text/plain",setupUrl);
  });
  portal.on("/",HTTP_GET,formPage);
  portal.on("/save",HTTP_POST,saveForm);
  portal.onNotFound([]() { portal.send(404,"text/plain",setupUrl); });
}

bool startPortal() {
  WiFi.setAutoReconnect(false);
  WiFi.disconnect();
  WiFi.mode(WIFI_AP);
  const IPAddress gateway(192,168,4,1);
  WiFi.softAPConfig(gateway,gateway,IPAddress(255,255,255,0));
  char id[20];
  snprintf(id,sizeof(id),"M5-Setup-%04X",unsigned(esp_random() & 0xffff));
  hotspot = id;
  constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  passcode = "";
  for (int i=0; i<12; ++i) passcode += alphabet[esp_random()%32];
  token = "";
  for (int i=0; i<4; ++i) token += String(esp_random(),HEX);
  saving = false;
  if (!WiFi.softAP(hotspot.c_str(),passcode.c_str(),1,0,1)) {
    WiFi.softAPdisconnect(true);
    joinWifi();
    return false;
  }
  formSent=false;
  usbUsed=0;
  while (Serial.available()) Serial.read();
  portal.begin();
  redirector.begin();
  dns.start(53,"*",gateway);
  openedAt = millis();
  return true;
}

void stopPortal() {
  dns.stop();
  redirector.stop();
  portal.stop();
  memset(usbLine,0,sizeof(usbLine));
  WiFi.softAPdisconnect(true);
  passcode = "";
  token = "";
  saving = false;
  joinWifi();
}
} // namespace pocket
