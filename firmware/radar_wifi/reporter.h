// 서버로 인원 보고 보내기
//  - report 초마다(기본 60초) 만든 보고를 큐에 넣고, 별도 작업(코어 0)이 HTTP(S) POST 로 보냄 -> 레이더 읽기를 막지 않음
//  - 인터넷이 끊기면 최대 MAXQ 개까지 쌓아 두었다가 다시 연결되면 오래된 것부터 보냄(실패하면 5초→최대 60초 간격으로 재시도)
//  - 설정(보드에 저장): set apiUrl=<주소>, set devId=<장치 ID>, set devKey=<장치 키>. apiUrl 이 비어 있으면 보내지 않음
//  - 시각은 NTP 로 맞춘 UTC (ISO-8601). 시각을 아직 모르면 보낼 때 시각으로 채움
//  - 보낸 결과는 'U,<번호>,<HTTP 코드>,<남은 개수>' 줄로 냄 (검증용)
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <time.h>

struct Report {
  uint32_t seq;
  time_t ts;            // 0 = 시각 모름
  float avgWaiting;
  int maxWaiting, samples, people, inZone, waiting;
};

class Reporter {
public:
  String url, devId, devKey, keyHeader, tmpl;
  uint32_t sent = 0, failed = 0;
  int lastCode = 0;

  void begin(Preferences &p, void (*log)(const String &)) {
    prefs = &p; logf = log;
    url = p.getString("apiUrl", ""); devId = p.getString("devId", ""); devKey = p.getString("devKey", "");
    keyHeader = p.getString("keyHeader", "X-Device-Key"); tmpl = p.getString("tmpl", "");
    nextSeq = p.getUInt("repSeq", 1);
    q = xQueueCreate(MAXQ, sizeof(Report));
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    xTaskCreatePinnedToCore(taskFn, "report", 8192, this, 1, nullptr, 0);
  }

  bool set(const String &key, const String &val) {
    if (key == "apiUrl") { url = val; prefs->putString("apiUrl", val); return true; }
    if (key == "devId")  { devId = val; prefs->putString("devId", val); return true; }
    if (key == "devKey") { devKey = val; prefs->putString("devKey", val); return true; }
    if (key == "keyHeader") { keyHeader = val.length() ? val : String("X-Device-Key"); prefs->putString("keyHeader", keyHeader); return true; }
    if (key == "tmpl") { tmpl = val; prefs->putString("tmpl", val); return true; }
    return false;
  }

  String describe() const {
    return "서버 " + (url.length() ? url : String("(없음: 보내지 않음)")) + " 장치 " + (devId.length() ? devId : String("-")) +
           " 키 " + (devKey.length() ? String("설정됨") : String("없음")) + " 대기열 " + String(pending()) +
           " 성공 " + String(sent) + " 실패 " + String(failed) + " 마지막 " + String(lastCode);
  }

  int pending() const { return q ? (int)uxQueueMessagesWaiting(q) : 0; }

  // 보고 하나 넣기. 큐가 차면 가장 오래된 것을 버림
  uint32_t push(float avg, int mx, int samples, int people, int inZone, int waiting) {
    Report r{nextSeq++, now(), avg, mx, samples, people, inZone, waiting};
    if (nextSeq % 10 == 0) prefs->putUInt("repSeq", nextSeq);   // 재시작해도 번호가 겹치지 않게 (10개마다 저장)
    if (uxQueueSpacesAvailable(q) == 0) { Report old; xQueueReceive(q, &old, 0); dropped++; }
    xQueueSend(q, &r, 0);
    return r.seq;
  }

  static time_t now() { time_t t = time(nullptr); return t > 1700000000 ? t : 0; }

  // 서버로 보낼 JSON. 기본 형식 또는 설정한 틀(tmpl)의 {이름}을 값으로 바꿔 보냄 -> 백엔드 형식이 바뀌어도 펌웨어를 다시 안 올려도 됨
  //   쓸 수 있는 이름: {deviceId} {seq} {measuredAt} {avgWaiting} {maxWaiting} {samples} {people} {inZone} {waiting} {waitingRounded}
  String body(const Report &r) const {
    if (tmpl.length()) {
      char ts[32] = "null"; time_t t = r.ts ? r.ts : now();
      if (t) { struct tm g; gmtime_r(&t, &g); strftime(ts, sizeof(ts), "\"%Y-%m-%dT%H:%M:%SZ\"", &g); }
      String s = tmpl;
      s.replace("{deviceId}", devId); s.replace("{seq}", String(r.seq)); s.replace("{measuredAt}", ts);
      s.replace("{avgWaiting}", String(r.avgWaiting, 2)); s.replace("{maxWaiting}", String(r.maxWaiting));
      s.replace("{samples}", String(r.samples)); s.replace("{people}", String(r.people));
      s.replace("{inZone}", String(r.inZone)); s.replace("{waitingRounded}", String((int)lroundf(r.avgWaiting)));
      s.replace("{waiting}", String(r.waiting));
      return s;
    }
    char ts[32] = "";
    time_t t = r.ts ? r.ts : now();
    if (t) { struct tm g; gmtime_r(&t, &g); strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &g); }
    char b[320];
    snprintf(b, sizeof(b),
      "{\"deviceId\":\"%s\",\"seq\":%lu,\"measuredAt\":%s%s%s,\"avgWaiting\":%.2f,\"maxWaiting\":%d,"
      "\"samples\":%d,\"people\":%d,\"inZone\":%d,\"waiting\":%d}",
      devId.c_str(), (unsigned long)r.seq, t ? "\"" : "", t ? ts : "null", t ? "\"" : "",
      r.avgWaiting, r.maxWaiting, r.samples, r.people, r.inZone, r.waiting);
    return String(b);
  }

private:
  static const int MAXQ = 120;   // 60초 보고면 2시간치
  Preferences *prefs = nullptr;
  void (*logf)(const String &) = nullptr;
  QueueHandle_t q = nullptr;
  uint32_t nextSeq = 1, dropped = 0;

  int post(const Report &r) {
    String u = url;
    u.replace("{id}", devId);
    HTTPClient http;
    NetworkClientSecure tls;
    NetworkClient plain;
    bool ok;
    if (u.startsWith("https://")) { tls.setInsecure(); ok = http.begin(tls, u); }   // 인증서 확인 생략(서버 인증서가 바뀌어도 펌웨어 수정 없이 동작)
    else ok = http.begin(plain, u);
    if (!ok) return -100;
    http.setTimeout(8000);
    http.addHeader("Content-Type", "application/json");
    if (devKey.length()) http.addHeader(keyHeader, devKey);
    int code = http.POST(body(r));
    http.end();
    return code;
  }

  static void taskFn(void *arg) {
    Reporter *self = (Reporter *)arg;
    uint32_t wait = 5000;
    for (;;) {
      Report r;
      if (!self->url.length() || WiFi.status() != WL_CONNECTED || xQueuePeek(self->q, &r, 0) != pdTRUE) {
        vTaskDelay(pdMS_TO_TICKS(1000)); continue;
      }
      int code = self->post(r);
      self->lastCode = code;
      if (code >= 200 && code < 300) {
        xQueueReceive(self->q, &r, 0);
        self->sent++; wait = 5000;
        if (self->logf) self->logf("U," + String(r.seq) + "," + String(code) + "," + String(self->pending()));
      } else if (code >= 400 && code < 500 && code != 408 && code != 429) {
        // 형식·인증 오류는 다시 보내도 같으니 버리고 다음으로 (기록은 남김)
        xQueueReceive(self->q, &r, 0);
        self->failed++;
        if (self->logf) self->logf("U," + String(r.seq) + "," + String(code) + "," + String(self->pending()) + ",버림");
      } else {
        self->failed++;
        if (self->logf) self->logf("U," + String(r.seq) + "," + String(code) + "," + String(self->pending()) + ",재시도");
        vTaskDelay(pdMS_TO_TICKS(wait));
        wait = min<uint32_t>(wait * 2, 60000);
      }
    }
  }
};
