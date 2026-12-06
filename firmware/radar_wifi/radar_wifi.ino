/*
  도와드림 LD6001A Wi-Fi 펌웨어 (ESP32-S3)
  ------------------------------------------
  radar_position.ino 기능 + Wi-Fi.
  - 처음 켜거나 저장된 Wi-Fi에 못 붙으면 설정용 Wi-Fi "Dowadream-Setup" 을 엽니다.
    휴대폰으로 거기에 접속 -> 자동으로 뜨는 화면(안 뜨면 http://192.168.4.1)에서 집 Wi-Fi를 고르고 비밀번호 입력.
    비밀번호는 보드 안(NVS)에만 저장됩니다.
  - 연결되면 같은 Wi-Fi의 휴대폰/노트북에서 http://dowadream.local 또는 http://<IP> 로 실시간 화면을 봅니다.
  - USB 시리얼(115200)로도 같은 줄이 계속 나옵니다. 시리얼에 'w' 를 보내면 Wi-Fi 설정을 지우고 재시작.

  줄 형식: P,x,y,z(mm) / T,id,x,y,z,vx,vy / F,frame,사람수,점수,millis / S,바이트,정상,버림 / # 안내
*/
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <ArduinoOTA.h>
#include <Update.h>
#include "page.h"
#include "counter.h"
#include "status_led.h"
#include "reporter.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
// 시험용: USB 전원이 약해 Wi-Fi 켤 때 전압 감시(Brownout)가 보드를 재시작시킴 -> 임시로 끔.
// 전원 보강(센서 별도 전원, 470uF 커패시터) 후에는 이 줄을 false로 바꿔 다시 켜기.
const bool DISABLE_BROWNOUT = false;

// ---------------- 레이더 ----------------
HardwareSerial radar(1);
#define RADAR_RX 16
#define RADAR_TX 17
const uint32_t RADAR_BAUD = 115200;
const int MAX_POINTS = 25;
static uint8_t buf[6144];
static size_t blen = 0;
uint32_t rxBytes = 0, okFrames = 0, badFrames = 0, lastStat = 0, lastOk = 0;
static const uint8_t HEAD[8] = {1, 2, 3, 4, 5, 6, 7, 8};

// ---------------- 보드 안 인원 계산 ----------------
PeopleCounter counter;
Preferences cprefs;          // 인원 계산 설정 (NVS 'count')
uint32_t lastCount = 0;
StatusLed led;
uint32_t ledTestUntil = 0;
// Wi-Fi로 펌웨어 올리기(OTA): 비밀번호를 USB로 'set otaPass=...' 해 둔 보드만, 켜진 뒤 10분 동안만 받음
bool otaOn = false, updAuth = false;
void startOta() {
  String pw = cprefs.getString("otaPass", "");
  if (!pw.length() || otaOn || WiFi.status() != WL_CONNECTED) return;
  ArduinoOTA.setHostname("dowadream");
  ArduinoOTA.setPassword(pw.c_str());
  ArduinoOTA.onStart([]() { radar.print("AT+STOP\n"); Serial.println("# Wi-Fi 업로드 시작"); });
  ArduinoOTA.begin();
  otaOn = true;
  emit("# Wi-Fi 업로드(OTA) 받는 중: 켜진 뒤 10분 동안");
}

// ---------------- Wi-Fi / 웹 ----------------
WebServer server(80);
DNSServer dns;
Preferences prefs;
bool portalMode = false;
uint32_t portalSince = 0, lastIpMsg = 0;
// Wi-Fi 송신 세기. 켤 때 순간 전류가 커서 USB 전원이 약하면 전압이 떨어져 재부팅(Brownout)됨 -> 낮춰서 시작
const wifi_power_t TX_POWER = WIFI_POWER_8_5dBm;

// 최근 줄 보관 (웹페이지가 /data?since=N 으로 가져감)
const int RING = 1500;
String ring[RING];
uint32_t seqN = 0;

SemaphoreHandle_t emitLock = xSemaphoreCreateMutex();   // 서버 전송 작업(다른 코어)도 줄을 내므로 잠금
void emit(const String &s) {
  xSemaphoreTake(emitLock, portMAX_DELAY);
  Serial.println(s);
  ring[seqN % RING] = s;
  seqN++;
  xSemaphoreGive(emitLock);
}
Reporter rep;
String adminPw();
void emitf(const char *fmt, ...) {
  char tmp[160];
  va_list ap; va_start(ap, fmt); vsnprintf(tmp, sizeof(tmp), fmt, ap); va_end(ap);
  emit(String(tmp));
}

uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
float f32(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
int mm(float m) { return isfinite(m) ? (int)lroundf(m * 1000.0f) : 0; }

void startRadar() {
  emit("# 센서 설정: AT+STOP -> AT+DEBUG=2 -> AT+START");
  radar.print("AT+STOP\n");    delay(300);
  radar.print("AT+DEBUG=2\n"); delay(300);
  radar.print("AT+START\n");   delay(300);
}

void dropFront(size_t n) {
  if (n >= blen) { blen = 0; return; }
  memmove(buf, buf + n, blen - n);
  blen -= n;
}

// 센서가 보내는 글자 답(AT+OK, AT+READ의 {...})을 바이너리 프레임 사이에서 골라 '# 센서:' 줄로 내보냄
String sensorText;
void sensorByte(uint8_t c) {
  if (sensorText.startsWith("{")) {          // AT+READ 답은 여러 줄짜리 {...}
    if (c == '}') { sensorText += '}'; sensorText.replace("\"", ""); emit("# 센서: " + sensorText); sensorText = ""; }
    else if (c == '\t' || c == '\r') {}
    else if (c == '\n') sensorText += ' ';
    else if (c >= 0x20 && c < 0x7F && sensorText.length() < 800) sensorText += (char)c;
    else sensorText = "";
    return;
  }
  if (c == '\n' || c == '\r') {
    if (sensorText.startsWith("AT") || sensorText.startsWith("{")) emit("# 센서: " + sensorText);
    sensorText = "";
  } else if (c >= 0x20 && c < 0x7F) {
    if (sensorText.length() < 800) sensorText += (char)c;
  } else sensorText = "";
}

// USB 시리얼 명령: 한 줄씩. "AT+..." 는 센서로 그대로 전달.
//   r = 센서 다시 설정, w = Wi-Fi 설정 지우고 재시작, cfg = 센서 설정값 읽기(AT+READ, 잠깐 멈췄다 다시 시작)
void runCommand(String cmd) {
  cmd.trim();
  if (!cmd.length()) return;
  if (cmd == "r") startRadar();
  else if (cmd == "w") { prefs.clear(); emit("# Wi-Fi 설정 지움 -> 재시작"); delay(300); ESP.restart(); }
  else if (cmd == "cfg") {
    emit("# 센서 설정값 읽기");
    radar.print("AT+STOP\n"); delay(400);
    radar.print("AT+READ\n");
    uint32_t t = millis();
    while (millis() - t < 2500) { while (radar.available()) sensorByte(radar.read()); delay(5); }
    startRadar();
  } else if (cmd == "show") { emit("# 인원 계산 설정: " + counter.describe()); emit("# " + rep.describe()); }
  else if (cmd == "report now") {             // 지금 값으로 보고 하나를 바로 보냄 (전송 시험용)
    uint32_t s = rep.push(counter.waiting, counter.waiting, 1, counter.people, counter.inZone, counter.waiting);
    emitf("R,%.2f,%d,%d,%lu", (float)counter.waiting, counter.waiting, 1, (unsigned long)s);
  }
  else if (cmd.startsWith("set ") && !cmd.startsWith("set led") && !cmd.startsWith("set otaPass")) {   // 예: set dwell=30
    String kv = cmd.substring(4); int eq = kv.indexOf('=');
    if (eq > 0 && rep.set(kv.substring(0, eq), kv.substring(eq + 1))) emit("# 바꿈: " + rep.describe());
    else if (eq > 0 && counter.set(cprefs, kv.substring(0, eq), kv.substring(eq + 1))) { counter.reset(); emit("# 바꿈: " + counter.describe()); }
    else emit("# 설정 이름을 모름: " + kv);
  } else if (cmd.startsWith("set ledPin=") || cmd.startsWith("set ledBri=")) {   // LED 핀(48 또는 38), 밝기 0~255
    int v = cmd.substring(cmd.indexOf('=') + 1).toInt();
    if (cmd.indexOf("ledPin") > 0) cprefs.putInt("ledPin", v); else cprefs.putInt("ledBri", v);
    led.write0(); led.begin(cprefs.getInt("ledPin", -1), cprefs.getInt("ledBri", 40));
    emitf("# LED 핀 %d, 밝기 %d", led.pin, led.bright);
  } else if (cmd.startsWith("set otaPass=")) { cprefs.putString("otaPass", cmd.substring(12)); emit("# OTA 비밀번호 저장, 재시작하면 적용"); }
  else if (cmd == "unlock") { cprefs.remove("adminPw"); emit("# 잠금 풀림 (관리 비밀번호 지움)"); }
  else if (cmd == "led test") { ledTestUntil = millis() + 8000; emit("# LED 시험: 빨-초-파-흰 8초"); }
  else if (cmd == "demo") {                  // 시연용: 3초 머물면 대기, 10초마다 보고, 끊김 3초
    counter.set(cprefs, "dwell", "3"); counter.set(cprefs, "report", "10"); counter.set(cprefs, "hold", "3");
    counter.reset(); emit("# 시연 모드: " + counter.describe());
  } else if (cmd == "normal") {                // 병원 설치용 기본값
    counter.set(cprefs, "dwell", "30"); counter.set(cprefs, "report", "60"); counter.set(cprefs, "hold", "5");
    counter.reset(); emit("# 기본 모드: " + counter.describe());
  } else if (cmd.startsWith("xAT")) {   // 진단용: 보내고 2초 동안 받은 바이트를 그대로(글자/16진) 보여 줌
    cmd.remove(0, 1);
    while (radar.available()) radar.read();
    radar.print(cmd + "\n");
    String s = "# 답(" + cmd + "): "; uint32_t t = millis(); int n = 0;
    while (millis() - t < 2000 && n < 600) {
      while (radar.available() && n < 600) { int c = radar.read(); n++;
        if (c >= 0x20 && c < 0x7F) s += (char)c; else { char hx[6]; snprintf(hx, 6, "<%02X>", c); s += hx; } }
      delay(2);
    }
    emit(s);
  } else if (cmd.startsWith("AT")) { emit("# 센서로 보냄: " + cmd); radar.print(cmd + "\n"); }
  else emit("# 모르는 명령: " + cmd);
}
String usbLine; uint32_t usbLast = 0;
void pollUsbCommands() {
  while (Serial.available()) {
    char c = Serial.read(); usbLast = millis();
    if (c == '\n' || c == '\r') { runCommand(usbLine); usbLine = ""; }
    else if (usbLine.length() < 120) usbLine += c;
  }
  // 줄바꿈 없이 한 글자만 보낸 경우(예전 방식 'r', 'w')
  if (usbLine.length() == 1 && millis() - usbLast > 300) { runCommand(usbLine); usbLine = ""; }
}

bool parseOne() {
  size_t h = 0;
  while (h + 8 <= blen && memcmp(buf + h, HEAD, 8) != 0) h++;
  if (h + 8 > blen) { if (blen > 7) dropFront(blen - 7); return false; }
  if (h) dropFront(h);
  if (blen < 32) return false;
  uint32_t len = u32(buf + 8), frame = u32(buf + 12);
  if (len < 32 || len > sizeof(buf)) { badFrames++; dropFront(1); return true; }
  if (blen < len) return false;
  uint32_t tlv1 = u32(buf + 16), plen = u32(buf + 20), tlen = 0;
  bool ok = tlv1 == 1 && plen % 25 == 0 && 24 + plen + 8 <= len;
  if (ok) { uint32_t tlv2 = u32(buf + 24 + plen); tlen = u32(buf + 28 + plen);
            ok = tlv2 == 2 && tlen % 32 == 0 && 24 + plen + 8 + tlen == len; }
  if (!ok) { badFrames++; dropFront(1); return true; }

  int np = plen / 25, stepP = np > MAX_POINTS ? (np + MAX_POINTS - 1) / MAX_POINTS : 1;
  uint32_t now = millis();
  for (int i = 0; i < np; i++) {              // 인원 계산에는 줄이지 않은 모든 점을 씀
    const uint8_t *p = buf + 24 + i * 25;
    counter.addPoint(f32(p), f32(p + 4), f32(p + 8), now);
  }
  for (uint32_t i = 0; i < tlen / 32; i++) {
    const uint8_t *t = buf + 32 + plen + i * 32;
    counter.addSensorTrack(f32(t + 8), f32(t + 12), f32(t + 16));
  }
  counter.endFrame(now);
  counter.rawSensor = tlen / 32;
  for (int i = 0; i < np; i += stepP) {
    const uint8_t *p = buf + 24 + i * 25;
    emitf("P,%d,%d,%d", mm(f32(p)), mm(f32(p + 4)), mm(f32(p + 8)));
  }
  int nt = tlen / 32;
  const uint8_t *t0 = buf + 32 + plen;
  for (int i = 0; i < nt; i++) {
    const uint8_t *t = t0 + i * 32;
    emitf("T,%lu,%d,%d,%d,%d,%d", (unsigned long)u32(t + 4), mm(f32(t + 8)), mm(f32(t + 12)),
          mm(f32(t + 16)), mm(f32(t + 20)), mm(f32(t + 24)));
  }
  emitf("F,%lu,%d,%d,%lu", (unsigned long)frame, nt, np, (unsigned long)millis());
  okFrames++; lastOk = millis();
  dropFront(len);
  return true;
}

// ---------------- 웹 핸들러 ----------------
void jsonEsc(String &o, const String &s) {
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
}

void handleData() {
  uint32_t since = server.arg("since").toInt();
  uint32_t oldest = seqN > RING ? seqN - RING : 0;     // 남아 있는 가장 오래된 seq-1
  if (since < oldest) since = oldest;
  if (since > seqN) since = oldest;    // 보드 재시작 후 페이지가 큰 번호를 들고 있을 때
  String out; out.reserve(24000);
  out += "{\"port\":\"Wi-Fi\",\"status\":\"open\",\"seq\":"; out += seqN; out += ",\"lines\":[";
  int cnt = 0;
  for (uint32_t s = since + 1; s <= seqN && cnt < 700; s++, cnt++) {
    if (cnt) out += ',';
    out += "{\"seq\":"; out += s; out += ",\"t\":0,\"kind\":\"serial\",\"line\":\"";
    jsonEsc(out, ring[(s - 1) % RING]);
    out += "\"}";
  }
  out += "]}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json; charset=utf-8", out);
}

// ---- 저장된 Wi-Fi 여러 개 (병원, 시연장, 휴대폰 핫스팟 등 최대 5개). 켤 때 주변에서 가장 센 것에 붙음 ----
const int NSAVED = 5;
String savedSsid(int i) { return prefs.getString(("s" + String(i)).c_str(), ""); }
String savedPass(int i) { return prefs.getString(("p" + String(i)).c_str(), ""); }
void migrateOldWifi() {          // 예전 펌웨어의 ssid/pass 한 개를 0번 칸으로 옮김
  String o = prefs.getString("ssid", "");
  if (o.length() && !savedSsid(0).length()) { prefs.putString("s0", o); prefs.putString("p0", prefs.getString("pass", "")); }
  if (o.length()) { prefs.remove("ssid"); prefs.remove("pass"); }
}
void saveWifi(const String &ssid, const String &pass) {   // 같은 이름이면 덮어쓰고, 새 이름은 맨 앞에 (가장 오래된 것이 밀려남)
  String s[NSAVED], p[NSAVED]; int n = 0;
  s[n] = ssid; p[n] = pass; n++;
  for (int i = 0; i < NSAVED && n < NSAVED; i++) { String x = savedSsid(i); if (x.length() && x != ssid) { s[n] = x; p[n] = savedPass(i); n++; } }
  for (int i = 0; i < NSAVED; i++) { prefs.putString(("s" + String(i)).c_str(), i < n ? s[i] : ""); prefs.putString(("p" + String(i)).c_str(), i < n ? p[i] : ""); }
}
bool anySaved() { for (int i = 0; i < NSAVED; i++) if (savedSsid(i).length()) return true; return false; }
// 주변을 스캔해서 저장된 것 중 가장 센 Wi-Fi 번호 (-1 = 없음)
int bestSaved() {
  int n = WiFi.scanNetworks(), best = -1, bestRssi = -999;
  for (int k = 0; k < n; k++) for (int i = 0; i < NSAVED; i++)
    if (savedSsid(i).length() && WiFi.SSID(k) == savedSsid(i) && WiFi.RSSI(k) > bestRssi) { best = i; bestRssi = WiFi.RSSI(k); }
  return best;
}

String htmlEsc(String s) { s.replace("&", "&amp;"); s.replace("'", "&#39;"); s.replace("<", "&lt;"); s.replace("\"", "&quot;"); return s; }

String setupPage(const String &msg) {
  int n = WiFi.scanNetworks();
  String h = F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>도와드림 Wi-Fi 설정</title><style>body{font:16px system-ui;margin:24px;max-width:420px}"
               "select,input,button{font:inherit;width:100%;padding:10px;margin:6px 0;box-sizing:border-box}"
               "button{background:#2f6fde;color:#fff;border:0;border-radius:8px}.g{color:#666;font-size:14px}</style>"
               "<h2>도와드림 장치 Wi-Fi 설정</h2>");
  if (WiFi.status() == WL_CONNECTED)
    h += "<p>지금 연결: <b>" + htmlEsc(WiFi.SSID()) + "</b> (" + WiFi.localIP().toString() + ", " + String(WiFi.RSSI()) + "dBm)</p>";
  else h += F("<p>지금 인터넷 Wi-Fi에 연결되어 있지 않습니다.</p>");
  if (msg.length()) h += "<p style='color:#d64545'>" + msg + "</p>";
  h += F("<form method=post action=/save><label>Wi-Fi 이름</label><select name=ssid>");
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i); if (!s.length()) continue;
    String e = htmlEsc(s);
    h += "<option value='" + e + "'>" + e + " (" + String(WiFi.RSSI(i)) + "dBm" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? ", 비밀번호 없음" : "") + ")</option>";
  }
  h += F("</select><label>목록에 없으면 직접 입력 (숨긴 Wi-Fi)</label><input name=ssid2 placeholder='Wi-Fi 이름'>"
         "<label>비밀번호</label><input name=pass type=password>"
         "<button>저장하고 연결</button></form>"
         "<p class=g>2.4GHz Wi-Fi만 됩니다(아이폰 핫스팟은 '호환성 최대화' 켜기). 로그인 화면이 뜨는 공용 Wi-Fi(카페·병원 손님용)는 안 됩니다. 최대 5개까지 기억하고, 켤 때 주변에서 가장 센 것에 붙습니다.</p>");
  String saved;
  for (int i = 0; i < NSAVED; i++) if (savedSsid(i).length()) saved += "<li>" + htmlEsc(savedSsid(i)) + "</li>";
  if (saved.length()) h += "<p class=g>저장된 Wi-Fi:</p><ul class=g>" + saved + "</ul><form method=post action=/forget><button style='background:#999'>저장된 Wi-Fi 모두 지우기</button></form>";
  h += F("<p><a href=/>실시간 화면으로</a></p>");
  return h;
}

// 저장하고 재시작 없이 바로 연결 시도. 보드 자체 Wi-Fi는 켜 둔 채로 결과(새 IP)를 같은 화면에서 보여 줌
String pendingSsid; uint32_t pendingAt = 0;
void handleSave() {
  String ssid = server.arg("ssid2").length() ? server.arg("ssid2") : server.arg("ssid");
  ssid.trim();
  if (!ssid.length()) { server.send(200, "text/html; charset=utf-8", setupPage("Wi-Fi 이름이 비어 있습니다.")); return; }
  saveWifi(ssid, server.arg("pass"));
  emitf("# Wi-Fi '%s' 저장, 연결 시도", ssid.c_str());
  String h = F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<style>body{font:16px system-ui;margin:24px;max-width:420px}b{font-size:20px}</style>"
               "<h2>연결하는 중…</h2><p id=m>최대 20초 걸립니다. 이 화면을 닫지 마세요.</p>"
               "<script>let n=0;async function t(){n++;try{const r=await(await fetch('/wifistatus')).json();"
               "if(r.ok){document.querySelector('h2').textContent='연결됐습니다';document.getElementById('m').innerHTML="
               "'<b>'+r.ssid+'</b>에 연결. 장치 주소: <b>http://'+r.ip+'</b><br><br>휴대폰을 같은 Wi-Fi로 바꾼 뒤 위 주소를 여세요. (http://dowadream.local 도 됩니다.) 이 설정용 Wi-Fi(Dowadream-Setup)는 3분 뒤 꺼집니다.';return}"
               "if(r.fail||n>25){document.querySelector('h2').textContent='연결 실패';document.getElementById('m').innerHTML="
               "'비밀번호나 2.4GHz 여부를 확인해 주세요. <a href=/wifi>다시 설정</a>';return}}catch(e){}setTimeout(t,1000)}setTimeout(t,2000)</script>");
  server.send(200, "text/html; charset=utf-8", h);
  delay(300);
  if (!portalMode) {       // 다른 Wi-Fi로 옮기는 중 접속이 끊겨도 설정용 Wi-Fi로 다시 들어올 수 있게
    WiFi.mode(WIFI_AP_STA); { String pw = adminPw(); if (pw.length() >= 8) WiFi.softAP("Dowadream-Setup", pw.c_str()); else WiFi.softAP("Dowadream-Setup"); } dns.start(53, "*", WiFi.softAPIP()); portalMode = true; portalSince = millis();
  }
  WiFi.disconnect(false);
  WiFi.begin(ssid.c_str(), server.arg("pass").c_str());
  pendingSsid = ssid; pendingAt = millis();
}
// ---- 잠금: 관리 비밀번호(보드에만 저장)를 정하면 값을 바꾸는 화면·기능은 비밀번호를 물음 (사용자 이름 admin) ----
// 실시간 화면(/), /data, /count 는 그대로 열림. 비밀번호를 잊으면 USB로 PC에 꽂고 시리얼로 'unlock' 을 보내면 지워짐
String adminPw() { return cprefs.getString("adminPw", ""); }
bool authed() {
  String pw = adminPw();
  if (!pw.length() || server.authenticate("admin", pw.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, "Dowadream", "비밀번호가 필요합니다");
  return false;
}

String settingsPage(const String &msg) {
  const CounterCfg &c = counter.cfg;
  auto row = [](const char *label, const char *name, const String &val, const char *hint) {
    return String("<label>") + label + "</label><input name=" + name + " value='" + htmlEsc(val) + "'><div class=g>" + hint + "</div>";
  };
  String h = F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>도와드림 장치 설정</title><style>body{font:16px system-ui;margin:24px;max-width:520px}"
               "input,select,textarea,button{font:inherit;width:100%;padding:9px;margin:4px 0;box-sizing:border-box}"
               "button{background:#2f6fde;color:#fff;border:0;border-radius:8px;margin-top:14px}.g{color:#777;font-size:13px;margin-bottom:8px}"
               "h3{margin:22px 0 6px;border-top:1px solid #ddd;padding-top:14px}</style><h2>도와드림 장치 설정</h2>");
  if (msg.length()) h += "<p style='color:#1f9d55'>" + msg + "</p>";
  char st[200];
  snprintf(st, sizeof(st), "<p>지금: 감지 %d · 구역 %d · 대기 %d명 / 서버 전송 성공 %lu, 대기열 %d, 마지막 응답 %d</p>",
           counter.people, counter.inZone, counter.waiting, (unsigned long)rep.sent, rep.pending(), rep.lastCode);
  h += st;
  h += F("<form method=post action=/settings><h3>동작 모드</h3><select name=mode><option value=''>그대로</option>"
         "<option value=demo>시연 모드 (3초 머물면 대기, 10초마다 보고)</option><option value=normal>평소 모드 (30초, 60초마다 보고)</option></select>");
  h += F("<h3>인원 세기</h3>");
  h += "<label>설치 방향</label><select name=mount><option value=1" + String(c.mount == 1 ? " selected" : "") + ">벽·정면 (앞을 봄)</option><option value=0" + String(c.mount == 0 ? " selected" : "") + ">천장 (아래를 봄)</option></select>";
  h += "<label>세는 방식</label><select name=src><option value=1" + String(c.src == 1 ? " selected" : "") + ">센서 자체 추적 (권장)</option><option value=0" + String(c.src == 0 ? " selected" : "") + ">반사점 직접 계산</option></select>";
  h += row("대기 구역 왼쪽 끝 X (m)", "zx0", String(c.zx0, 1), "장치 기준 왼쪽은 음수");
  h += row("대기 구역 오른쪽 끝 X (m)", "zx1", String(c.zx1, 1), "");
  h += row("대기 구역 가까운 쪽 (m)", "zy0", String(c.zy0, 1), "장치 앞 거리");
  h += row("대기 구역 먼 쪽 (m)", "zy1", String(c.zy1, 1), "");
  h += row("대기로 셀 머문 시간 (초)", "dwell", String(c.dwell, 0), "");
  h += row("서버 보고 주기 (초)", "report", String(c.report, 0), "");
  h += row("안 보여도 사람으로 유지 (초)", "hold", String(c.hold, 0), "");
  h += row("LED 밝기 (0~255)", "ledBri", String(led.bright), "0이면 끔");
  h += F("<h3>서버 전송</h3>");
  h += row("서버 주소", "apiUrl", rep.url, "비워 두면 보내지 않음. {id} 는 장치 ID로 바뀜. 예: https://서버/api/devices/{id}/reports");
  h += row("장치 ID", "devId", rep.devId, "");
  h += String("<label>장치 키</label><input name=devKey type=password placeholder='") + (rep.devKey.length() ? "저장됨 (바꿀 때만 입력)" : "없음") + "'><label style='font-size:14px'><input type=checkbox name=clearKey value=1 style='width:auto'> 키 지우기</label>";
  h += row("키를 담을 헤더 이름", "keyHeader", rep.keyHeader, "예: X-Device-Key 또는 Authorization (이때 키에 'Bearer ...' 까지 입력)");
  h += "<label>보낼 내용 틀 (비우면 기본 형식)</label><textarea name=tmpl rows=4>" + htmlEsc(rep.tmpl) + "</textarea><div class=g>쓸 수 있는 값: {deviceId} {seq} {measuredAt} {avgWaiting} {maxWaiting} {samples} {people} {inZone} {waiting} {waitingRounded}<br>기본 형식 예: " + htmlEsc(rep.body(Report{0, 0, 1.5, 2, 60, 2, 2, 1})) + "</div>";
  h += F("<h3>잠금</h3>");
  h += String("<p class=g>") + (adminPw().length() ? "잠금 켜짐: 설정·Wi-Fi 화면은 사용자 이름 <b>admin</b>과 관리 비밀번호를 물어봅니다. 설정용 Wi-Fi(Dowadream-Setup)도 같은 비밀번호로 잠깁니다."
                                                    : "잠금 꺼짐: 같은 Wi-Fi의 누구나 설정을 바꿀 수 있습니다.") + "</p>";
  h += F("<label>관리 비밀번호 새로 정하기 (8자 이상, 바꿀 때만 입력)</label><input name=newPw type=password autocomplete=new-password>"
         "<label>한 번 더</label><input name=newPw2 type=password autocomplete=new-password>"
         "<div class=g>잊으면: 장치를 USB로 PC에 꽂고 시리얼(115200)로 unlock 을 보내면 잠금이 풀립니다.</div>");
  h += F("<label style='font-size:14px'><input type=checkbox name=test value=1 style='width:auto'> 저장하고 시험 보고 하나 바로 보내기</label>"
         "<button>저장</button></form><p><a href=/>실시간 화면</a> · <a href=/wifi>Wi-Fi 설정</a></p>");
  return h;
}

void setupRoutes() {
  server.on("/data", handleData);
  // HTTP로 펌웨어 올리기: curl -F "f=@radar_wifi.ino.bin" "http://<IP>/update?pw=<비밀번호>"
  // (ArduinoOTA는 PC 방화벽이 보드의 되접속을 막아서 이 방식을 씀) 비밀번호가 저장된 보드에서, 켜진 뒤 10분 안에만
  server.on("/update", HTTP_POST, []() {
    bool ok = !Update.hasError() && updAuth;
    server.send(ok ? 200 : 403, "text/plain", ok ? "OK, 재시작" : "거부 또는 실패");
    if (ok) { delay(500); ESP.restart(); }
  }, []() {
    HTTPUpload &u = server.upload();
    if (u.status == UPLOAD_FILE_START) {
      String pw = cprefs.getString("otaPass", "");
      updAuth = pw.length() && server.arg("pw") == pw && millis() < 600000;
      if (!updAuth) return;
      radar.print("AT+STOP\n");
      emit("# HTTP 펌웨어 업로드 시작");
      Update.begin(UPDATE_SIZE_UNKNOWN);
    } else if (!updAuth) return;
    else if (u.status == UPLOAD_FILE_WRITE) Update.write(u.buf, u.currentSize);
    else if (u.status == UPLOAD_FILE_END) Update.end(true);
  });
  server.on("/count", []() {     // 보드가 판단한 현재 인원 (서버·시연 페이지용)
    char s[200];
    snprintf(s, sizeof(s), "{\"people\":%d,\"inZone\":%d,\"waiting\":%d,\"sensorTracks\":%d,\"uptime\":%lu,\"sent\":%lu,\"pending\":%d,\"lastCode\":%d}",
             counter.people, counter.inZone, counter.waiting, counter.rawSensor, (unsigned long)(millis() / 1000),
             (unsigned long)rep.sent, rep.pending(), rep.lastCode);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", s);
  });
  server.on("/cmd", HTTP_POST, []() {   // 시리얼 명령과 같은 것 (예: set dwell=30, demo, show)
    if (!authed()) return;
    runCommand(server.arg("c"));
    server.send(200, "application/json", "{\"ok\":true}");
  });
  server.on("/reset", HTTP_POST, []() { if (!authed()) return; server.send(200, "application/json", "{\"ok\":true}"); delay(300); ESP.restart(); });
  server.on("/settings", HTTP_GET, []() { if (!authed()) return; server.send(200, "text/html; charset=utf-8", settingsPage("")); });
  server.on("/settings", HTTP_POST, []() {
    if (!authed()) return;
    String msg = "저장했습니다.";
    String np = server.arg("newPw");
    if (np.length()) {
      if (np.length() < 8) msg = "관리 비밀번호는 8자 이상이어야 합니다. (비밀번호만 저장 안 됨)";
      else if (np != server.arg("newPw2")) msg = "두 비밀번호가 다릅니다. (비밀번호만 저장 안 됨)";
      else { cprefs.putString("adminPw", np); msg = "저장했고 잠금을 켰습니다. 다음부터 사용자 이름 admin 과 이 비밀번호로 들어옵니다."; emit("# 잠금 켜짐"); }
    }
    const char *ckeys[] = {"mount", "src", "zx0", "zx1", "zy0", "zy1", "dwell", "report", "hold"};
    for (auto k : ckeys) if (server.hasArg(k) && server.arg(k).length()) counter.set(cprefs, k, server.arg(k));
    counter.reset();
    const char *rkeys[] = {"apiUrl", "devId", "keyHeader", "tmpl"};
    for (auto k : rkeys) if (server.hasArg(k)) rep.set(k, server.arg(k));
    if (server.arg("devKey").length()) rep.set("devKey", server.arg("devKey"));   // 비워 두면 그대로
    if (server.arg("clearKey") == "1") rep.set("devKey", "");
    if (server.hasArg("ledBri") && server.arg("ledBri").length()) { cprefs.putInt("ledBri", server.arg("ledBri").toInt()); led.begin(cprefs.getInt("ledPin", -1), cprefs.getInt("ledBri", 40)); }
    String mode = server.arg("mode");
    if (mode == "demo" || mode == "normal") runCommand(mode);
    if (server.arg("test") == "1") runCommand("report now");
    emit("# 설정 화면에서 바꿈: " + counter.describe());
    server.send(200, "text/html; charset=utf-8", settingsPage(msg));
  });
  server.on("/save", HTTP_POST, []() { if (authed()) handleSave(); });
  server.on("/wifistatus", []() {
    bool ok = WiFi.status() == WL_CONNECTED && (!pendingSsid.length() || WiFi.SSID() == pendingSsid);
    bool fail = !ok && pendingAt && millis() - pendingAt > 20000;
    String s = "{\"ok\":" + String(ok ? "true" : "false") + ",\"fail\":" + String(fail ? "true" : "false") +
               ",\"ssid\":\"" + htmlEsc(WiFi.SSID()) + "\",\"ip\":\"" + WiFi.localIP().toString() + "\"}";
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", s);
  });
  server.on("/forget", HTTP_POST, []() {
    if (!authed()) return;
    for (int i = 0; i < NSAVED; i++) { prefs.remove(("s" + String(i)).c_str()); prefs.remove(("p" + String(i)).c_str()); }
    server.send(200, "text/html; charset=utf-8", setupPage("저장된 Wi-Fi를 모두 지웠습니다."));
  });
  server.on("/wifi", []() { if (!authed()) return; server.send(200, "text/html; charset=utf-8", setupPage("")); });
  server.on("/", []() { server.send_P(200, "text/html; charset=utf-8", PAGE_HTML); });   // 실시간 화면 (인터넷 없어도 됨)
  server.onNotFound([]() {   // 보드 자체 Wi-Fi에 붙은 휴대폰의 자동 팝업: Wi-Fi 저장 전엔 설정, 후엔 실시간 화면
    if (portalMode) {
      server.sendHeader("Location", WiFi.status() == WL_CONNECTED ? "http://192.168.4.1/" : "http://192.168.4.1/wifi");
      server.send(302, "text/plain", "");
    } else server.send(404, "text/plain", "not found");
  });
}

void startPortal(const char *why) {
  portalMode = true; portalSince = millis();
  WiFi.mode(WIFI_AP_STA);
  WiFi.setTxPower(TX_POWER);
  { String pw = adminPw(); if (pw.length() >= 8) WiFi.softAP("Dowadream-Setup", pw.c_str()); else WiFi.softAP("Dowadream-Setup"); }
  dns.start(53, "*", WiFi.softAPIP());
  emitf("# %s -> 보드 자체 Wi-Fi 'Dowadream-Setup' 열림. 휴대폰으로 접속 후 실시간 화면 http://192.168.4.1 , Wi-Fi 설정 http://192.168.4.1/wifi", why);
}

void onConnected();
void connectWifi() {
  migrateOldWifi();
  if (!anySaved()) { startPortal("저장된 Wi-Fi 없음"); return; }
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(TX_POWER);
  WiFi.setHostname("dowadream");
  int k = bestSaved();
  if (k < 0) { startPortal("저장된 Wi-Fi가 주변에 없음"); return; }
  String ssid = savedSsid(k), pass = savedPass(k);
  WiFi.begin(ssid.c_str(), pass.c_str());
  emitf("# Wi-Fi '%s' 연결 중...", ssid.c_str());
  uint32_t t = millis();
  led.set(StatusLed::CONNECTING);
  while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) { delay(30); led.update(); }
  if (WiFi.status() != WL_CONNECTED) { startPortal("Wi-Fi 연결 실패"); return; }
  onConnected();
}

bool mdnsOn = false;
uint32_t lastRetry = 0, lostSince = 0;
void onConnected() {
  WiFi.setAutoReconnect(true);
  if (!mdnsOn) { MDNS.begin("dowadream"); MDNS.addService("http", "tcp", 80); mdnsOn = true; }
  emitf("# Wi-Fi 연결됨: http://%s  (또는 http://dowadream.local)", WiFi.localIP().toString().c_str());
}

// 인터넷/공유기가 없어도 계속 쓰기: 연결이 1분 넘게 끊기면 보드 자체 Wi-Fi를 열고, 저장된 Wi-Fi는 2분마다 다시 찾음
void keepWifi() {
  bool up = WiFi.status() == WL_CONNECTED;
  static bool wasUp = false;
  if (up && !wasUp && portalMode) onConnected();
  wasUp = up;
  static uint32_t upSince = 0;
  if (up) {
    lostSince = 0;
    if (!upSince) upSince = millis();
    if (pendingSsid.length() && WiFi.SSID() == pendingSsid) { emitf("# 새 Wi-Fi 연결됨: http://%s", WiFi.localIP().toString().c_str()); pendingSsid = ""; pendingAt = 0; }
    if (portalMode && millis() - upSince > 180000) {   // 연결되고 3분 지나면 설정용 Wi-Fi 끄기
      dns.stop(); WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); portalMode = false;
      emit("# 설정용 Wi-Fi(Dowadream-Setup) 끔");
    }
    return;
  }
  upSince = 0;
  if (!lostSince) lostSince = millis();
  if (!portalMode && millis() - lostSince > 60000) startPortal("Wi-Fi 1분 넘게 끊김");
  if (pendingAt && millis() - pendingAt < 25000) return;   // 방금 저장한 Wi-Fi 연결 시도 중
  if (portalMode && anySaved() && millis() - lastRetry > 120000) {
    lastRetry = millis();
    int k = bestSaved();
    if (k >= 0) { emitf("# 저장된 Wi-Fi '%s' 다시 연결 시도", savedSsid(k).c_str()); WiFi.begin(savedSsid(k).c_str(), savedPass(k).c_str()); }
  }
}

void setup() {
  if (DISABLE_BROWNOUT) WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
  Serial.begin(115200);
  radar.setRxBufferSize(8192);
  radar.begin(RADAR_BAUD, SERIAL_8N1, RADAR_RX, RADAR_TX);
  prefs.begin("wifi", false);
  cprefs.begin("count", false);
  counter.load(cprefs);
  rep.begin(cprefs, [](const String &s) { emit(s); });
  led.begin(cprefs.getInt("ledPin", -1), cprefs.getInt("ledBri", 40));
  led.set(StatusLed::BOOT);
  delay(800);
  emit("# 도와드림 LD6001A Wi-Fi 펌웨어");
  emit("# 인원 계산 설정: " + counter.describe());
  setupRoutes();
  startRadar();
  delay(500);
  connectWifi();
  server.begin();
  lastOk = millis();
}

void loop() {
  while (radar.available()) {
    int c = radar.read(); rxBytes++; sensorByte(c);
    if (blen < sizeof(buf)) buf[blen++] = (uint8_t)c; else { dropFront(sizeof(buf) / 2); badFrames++; }
  }
  while (parseOne()) {}
  server.handleClient();
  if (portalMode) {
    dns.processNextRequest();
  }
  keepWifi();
  if (millis() < 600000) { startOta(); if (otaOn) ArduinoOTA.handle(); }

  pollUsbCommands();

  // LED 상태
  uint32_t nowL = millis();
  if (nowL < ledTestUntil) led.set(StatusLed::TEST);
  else if (nowL - lastOk > 3000) led.set(StatusLed::NO_SENSOR);
  else if (WiFi.status() != WL_CONNECTED && (pendingAt && nowL - pendingAt < 25000)) led.set(StatusLed::CONNECTING);   // 설정 화면에서 저장한 직후
  else if (portalMode && WiFi.status() != WL_CONNECTED) led.set(StatusLed::PORTAL);
  else if (WiFi.status() != WL_CONNECTED) led.set(StatusLed::CONNECTING);   // 끊겨서 다시 붙는 중 (1분 지나면 설정 모드)
  else if (counter.waiting > 0) led.set(StatusLed::WAITING);
  else if (counter.inZone > 0) led.set(StatusLed::PRESENT);
  else led.set(StatusLed::IDLE);
  // 서버 주소가 있는데 마지막 전송이 실패했거나 보고가 쌓이면 3초마다 빨강 번쩍
  led.alert = rep.url.length() && ((rep.lastCode != 0 && (rep.lastCode < 200 || rep.lastCode >= 300)) || rep.pending() > 2);
  led.update();

  if (millis() - lastStat >= 3000) {
    lastStat = millis();
    emitf("S,%lu,%lu,%lu", (unsigned long)rxBytes, (unsigned long)okFrames, (unsigned long)badFrames);
    if (rxBytes > 0 && okFrames == 0 && blen >= 16) {
      String s = "# 해석 못 한 데이터 앞부분:"; char hx[4];
      for (size_t i = 0; i < min(blen, (size_t)32); i++) { snprintf(hx, 4, " %02X", buf[i]); s += hx; }
      emit(s);
    }
    rxBytes = okFrames = badFrames = 0;
    if (millis() - lastOk > 10000) { emit("# 10초간 프레임 없음 -> 센서 다시 설정"); startRadar(); lastOk = millis(); }
  }
  if (millis() - lastCount >= 1000) {         // 1초마다 보드가 판단한 인원
    lastCount = millis();
    emitf("C,%d,%d,%d,%d,%d", counter.people, counter.inZone, counter.waiting, counter.clustersNow, counter.rawSensor);
    PeopleCounter::Pub ps[16]; int n = counter.list(ps, 16, millis());
    for (int i = 0; i < n; i++)
      emitf("H,%d,%d,%d,%d,%d", ps[i].id, (int)lroundf(ps[i].a * 1000), (int)lroundf(ps[i].b * 1000), (int)ps[i].stay, ps[i].zone ? 1 : 0);
    float avg; int mx, smp;
    if (counter.reportDue(millis(), avg, mx, smp)) {
      uint32_t s = rep.push(avg, mx, smp, counter.people, counter.inZone, counter.waiting);
      emitf("R,%.2f,%d,%d,%lu", avg, mx, smp, (unsigned long)s);   // 마지막 = 보고 번호 (서버 값과 맞춰 보는 용도)
    }
  }
  if (millis() - lastIpMsg >= 30000) {
    lastIpMsg = millis();
    if (WiFi.status() == WL_CONNECTED && portalMode) emitf("# Wi-Fi 연결 유지: http://%s  (보드 자체 Wi-Fi도 켜져 있음: 192.168.4.1)", WiFi.localIP().toString().c_str());
    else if (portalMode) emit("# 보드 자체 Wi-Fi 모드: 휴대폰으로 'Dowadream-Setup' 접속 -> 실시간 화면 http://192.168.4.1 , 설정 /wifi");
    else if (WiFi.status() == WL_CONNECTED) emitf("# Wi-Fi 연결 유지: http://%s  신호 %d dBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    else emit("# Wi-Fi 끊김, 다시 연결 중");
  }
}
