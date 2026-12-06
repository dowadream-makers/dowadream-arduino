// 보드 안에서 사람 수 세기 (monitor/index.html 의 정제 계산을 펌웨어로 옮긴 것)
//
// 1) 반사 점을 바닥 평면 좌표(가로 a, 앞 b, m)로 바꿈
//      천장 설치(mount=0, 설명서 권장): a=X, b=Y
//      벽 설치(mount=1, 문 위에서 앞을 봄): a=X, b=Z (센서가 앞 거리를 Z로 줌)
// 2) 너무 가깝거나 먼 점은 버림, 최근 win 초 점을 모아 DBSCAN(eps, minPts)으로 묶음
// 3) 묶음을 이전 사람과 가까운 순서로 이어 붙임. conf 초 이상 보이면 사람으로 확정, 안 보여도 hold 초 유지
// 4) 대기 구역 안 인원, 그중 dwell 초 이상 머문 인원(=대기 인원)을 셈
// 5) report 초마다 대기 인원의 평균·최대를 'R' 줄로 냄 (서버 전송용)
#pragma once
#include <Arduino.h>
#include <Preferences.h>

struct CounterCfg {
  int mount = 1;            // 0 천장, 1 벽(문 위)
  float eps = 0.4f;         // m
  int minPts = 5;
  float win = 1.0f;         // s
  float conf = 0.8f;        // s
  float hold = 5.0f;        // s
  float minR = 0.3f, maxR = 4.0f;   // m
  float zx0 = -2.0f, zx1 = 2.0f, zy0 = 0.8f, zy1 = 3.0f;  // 대기 구역 (m)
  float dwell = 30.0f;      // s 이상 머물면 '대기'
  float report = 60.0f;     // s 마다 보고
  int src = 1;              // 1 센서 자체 추적 사용(기본, 2026-12-06 실측에서 더 정확), 0 반사 점으로 직접 셈
};

class PeopleCounter {
public:
  CounterCfg cfg;

  void load(Preferences &p) {
    cfg.mount = p.getInt("mount", cfg.mount);
    cfg.eps = p.getFloat("eps", cfg.eps);       cfg.minPts = p.getInt("minPts", cfg.minPts);
    cfg.win = p.getFloat("win", cfg.win);       cfg.conf = p.getFloat("conf", cfg.conf);
    cfg.hold = p.getFloat("hold", cfg.hold);    cfg.minR = p.getFloat("minR", cfg.minR);
    cfg.maxR = p.getFloat("maxR", cfg.maxR);
    cfg.zx0 = p.getFloat("zx0", cfg.zx0); cfg.zx1 = p.getFloat("zx1", cfg.zx1);
    cfg.zy0 = p.getFloat("zy0", cfg.zy0); cfg.zy1 = p.getFloat("zy1", cfg.zy1);
    cfg.dwell = p.getFloat("dwell", cfg.dwell); cfg.report = p.getFloat("report", cfg.report);
    cfg.src = p.getInt("src", cfg.src);
  }

  // "key=value" 하나를 바꾸고 저장. 성공하면 true
  bool set(Preferences &p, const String &key, const String &val) {
    float f = val.toFloat(); int i = val.toInt();
    #define F_(k) if (key == #k) { cfg.k = f; p.putFloat(#k, f); return true; }
    #define I_(k) if (key == #k) { cfg.k = i; p.putInt(#k, i); return true; }
    I_(mount) F_(eps) I_(minPts) F_(win) F_(conf) F_(hold) F_(minR) F_(maxR)
    F_(zx0) F_(zx1) F_(zy0) F_(zy1) F_(dwell) F_(report) I_(src)
    #undef F_
    #undef I_
    return false;
  }

  String describe() const {
    char s[300];
    snprintf(s, sizeof(s),
      "mount=%d(%s) src=%d(%s) eps=%.2f minPts=%d win=%.1f conf=%.1f hold=%.1f minR=%.2f maxR=%.1f "
      "zone=X[%.1f,%.1f] 앞[%.1f,%.1f] dwell=%.0f report=%.0f",
      cfg.mount, cfg.mount ? "벽" : "천장", cfg.src, cfg.src ? "센서추적" : "반사점",
      cfg.eps, cfg.minPts, cfg.win, cfg.conf, cfg.hold, cfg.minR, cfg.maxR,
      cfg.zx0, cfg.zx1, cfg.zy0, cfg.zy1, cfg.dwell, cfg.report);
    return String(s);
  }

  void reset() { nWin = 0; nTr = 0; repN = 0; repSum = 0; repMax = 0; }

  // 센서 좌표(m) -> 바닥 평면 (a 가로, b 앞)
  void toFloor(float x, float y, float z, float &a, float &b) const {
    a = x; b = cfg.mount == 1 ? z : y;
  }

  void addPoint(float x, float y, float z, uint32_t now) {
    float a, b; toFloor(x, y, z, a, b);
    if (!isfinite(a) || !isfinite(b)) return;
    float r = hypotf(a, b);
    if (cfg.mount == 1 && b < cfg.minR) return;   // 벽 설치: 센서 바로 앞 잡음 버림 (천장은 바로 아래도 사람 자리)
    if (r > cfg.maxR) return;
    if (nWin >= MAXW) dropOldest();
    win_[nWin++] = {a, b, now};
  }

  void addSensorTrack(float x, float y, float z) {
    if (nSens >= MAXS) return;
    float a, b; toFloor(x, y, z, a, b);
    sens[nSens++] = {a, b};
  }

  // 프레임이 끝날 때 호출
  void endFrame(uint32_t now) {
    uint32_t w = (uint32_t)(cfg.win * 1000);
    int k = 0;
    for (int i = 0; i < nWin; i++) if (now - win_[i].t <= w) win_[k++] = win_[i];
    nWin = k;
    if (cfg.src == 1) clusterFromSensor(); else dbscan();
    associate(now);
    nSens = 0;
    tally(now);
  }

  // 지금 값
  int people = 0, inZone = 0, waiting = 0, rawSensor = 0, clustersNow = 0;

  // 보고 주기마다 true 와 함께 평균·최대 대기 인원을 줌
  bool reportDue(uint32_t now, float &avg, int &mx, int &samples) {
    if (!repStart) repStart = now;
    if (now - repStart < (uint32_t)(cfg.report * 1000)) return false;
    avg = repN ? (float)repSum / repN : 0; mx = repMax; samples = repN;
    repStart = now; repN = 0; repSum = 0; repMax = 0;
    return true;
  }

  // 확정된 사람 목록 (웹·시리얼 출력용)
  struct Pub { int id; float a, b; float stay; bool zone; };
  int list(Pub *out, int max, uint32_t now) const {
    int n = 0;
    for (int i = 0; i < nTr && n < max; i++) if (tr[i].ok)
      out[n++] = {tr[i].id, tr[i].a, tr[i].b, (now - tr[i].okAt) / 1000.0f, inZ(tr[i].a, tr[i].b)};
    return n;
  }

private:
  struct WP { float a, b; uint32_t t; };
  struct CL { float a, b; int n; };
  struct TR { int id; float a, b; uint32_t born, last, okAt, zoneSince; float seen; bool ok; };
  static const int MAXW = 400, MAXC = 16, MAXT = 16, MAXS = 12;
  WP win_[MAXW]; int nWin = 0;
  CL cl[MAXC]; int nCl = 0;
  TR tr[MAXT]; int nTr = 0;
  CL sens[MAXS]; int nSens = 0;
  int nextId = 1;
  uint32_t repStart = 0, lastTally = 0; int repN = 0, repSum = 0, repMax = 0;
  int8_t lab[MAXW]; uint16_t q[MAXW];

  bool inZ(float a, float b) const { return a >= cfg.zx0 && a <= cfg.zx1 && b >= cfg.zy0 && b <= cfg.zy1; }

  void dropOldest() { memmove(win_, win_ + 1, (nWin - 1) * sizeof(WP)); nWin--; }

  int neighbours(int i, uint16_t *out) {
    float e2 = cfg.eps * cfg.eps; int n = 0;
    for (int j = 0; j < nWin; j++) {
      float dx = win_[i].a - win_[j].a, dy = win_[i].b - win_[j].b;
      if (dx * dx + dy * dy <= e2) out[n++] = j;
    }
    return n;
  }

  static float median(float *v, int n) {
    for (int i = 1; i < n; i++) { float x = v[i]; int j = i - 1; while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
    return v[n / 2];
  }

  void dbscan() {
    static uint16_t nb[MAXW];
    const int UNSEEN = -1, NOISE = -2;
    for (int i = 0; i < nWin; i++) lab[i] = UNSEEN;
    int c = 0;
    for (int i = 0; i < nWin && c < MAXC; i++) {
      if (lab[i] != UNSEEN) continue;
      int n = neighbours(i, nb);
      if (n < cfg.minPts) { lab[i] = NOISE; continue; }
      lab[i] = c; int qn = 0;
      for (int k = 0; k < n; k++) q[qn++] = nb[k];
      while (qn) {
        int j = q[--qn];
        if (lab[j] == NOISE) lab[j] = c;
        if (lab[j] != UNSEEN) continue;
        lab[j] = c;
        int n2 = neighbours(j, nb);
        if (n2 >= cfg.minPts) for (int k = 0; k < n2 && qn < MAXW; k++) if (lab[nb[k]] == UNSEEN || lab[nb[k]] == NOISE) q[qn++] = nb[k];
      }
      c++;
    }
    static float va[MAXW], vb[MAXW];
    nCl = 0;
    for (int k = 0; k < c; k++) {
      int m = 0;
      for (int i = 0; i < nWin; i++) if (lab[i] == k) { va[m] = win_[i].a; vb[m] = win_[i].b; m++; }
      if (m) cl[nCl++] = {median(va, m), median(vb, m), m};
    }
    clustersNow = nCl;
  }

  void clusterFromSensor() {
    nCl = 0;
    for (int i = 0; i < nSens && nCl < MAXC; i++) {
      float r = hypotf(sens[i].a, sens[i].b);
      if (r <= cfg.maxR) cl[nCl++] = {sens[i].a, sens[i].b, 1};
    }
    clustersNow = nCl;
  }

  void associate(uint32_t now) {
    bool ut[MAXT] = {0}, uc[MAXC] = {0};
    float gate = max(0.8f, cfg.eps * 2);
    // 가까운 쌍부터 이음 (개수가 적어 단순 반복)
    while (true) {
      float best = gate; int bi = -1, bj = -1;
      for (int i = 0; i < nTr; i++) if (!ut[i])
        for (int j = 0; j < nCl; j++) if (!uc[j]) {
          float d = hypotf(tr[i].a - cl[j].a, tr[i].b - cl[j].b);
          if (d < best) { best = d; bi = i; bj = j; }
        }
      if (bi < 0) break;
      ut[bi] = uc[bj] = true;
      TR &t = tr[bi]; float al = 0.4f;   // 0.6 만큼 이전 위치 유지 (화면의 smooth 기본값)
      float dt = max(0.05f, (now - t.last) / 1000.0f);
      t.a += al * (cl[bj].a - t.a); t.b += al * (cl[bj].b - t.b);
      t.last = now; t.seen += dt;
    }
    for (int j = 0; j < nCl; j++) if (!uc[j] && nTr < MAXT)
      tr[nTr++] = {nextId++, cl[j].a, cl[j].b, now, now, 0, 0, 0, false};
    // 확정 / 삭제 / 겹친 것 합치기
    int k = 0;
    for (int i = 0; i < nTr; i++) {
      TR &t = tr[i];
      if (!t.ok && t.seen >= cfg.conf) { t.ok = true; t.okAt = now; }
      uint32_t keep = t.ok ? (uint32_t)(cfg.hold * 1000) : 400;
      if (now - t.last > keep) continue;
      bool dup = false;
      for (int o = 0; o < k; o++) if (hypotf(tr[o].a - t.a, tr[o].b - t.b) < cfg.eps * 0.8f) { dup = true; break; }
      if (!dup) tr[k++] = t;
    }
    nTr = k;
  }

  void tally(uint32_t now) {
    int p = 0, z = 0, w = 0;
    for (int i = 0; i < nTr; i++) {
      TR &t = tr[i];
      if (!t.ok) continue;
      p++;
      if (inZ(t.a, t.b)) {
        z++;
        if (!t.zoneSince) t.zoneSince = now;
        if (now - t.zoneSince >= (uint32_t)(cfg.dwell * 1000)) w++;
      } else t.zoneSince = 0;
    }
    people = p; inZone = z; waiting = w;
    if (now - lastTally >= 1000) {   // 보고용 표본은 1초에 하나
      lastTally = now; repN++; repSum += w; if (w > repMax) repMax = w;
    }
  }
};
