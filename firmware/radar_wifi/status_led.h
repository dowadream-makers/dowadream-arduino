// 보드에 달린 RGB LED(WS2812) 하나로 상태 표시. 케이스 정면의 얇은 창으로 비쳐 보이게 하는 용도.
// ESP32-S3-DevKitC-1 은 GPIO48(v1.0) 또는 GPIO38(v1.1). 기본(-1)은 두 핀 모두에 씀. 확인되면 'set ledPin=38' 처럼 고정.
//
//   흰색               : 켜지는 중
//   파랑 빠른 깜빡임   : Wi-Fi에 연결하는 중 (켤 때, 설정 화면에서 저장한 직후, 끊겨서 다시 붙는 중)
//   보라 숨쉬기        : 설정용 Wi-Fi(Dowadream-Setup) 열림, 인터넷 Wi-Fi 없음 -> 휴대폰으로 설정
//   빨강 깜빡임        : 센서 데이터가 안 들어옴 (배선·전원 확인)
//   초록 / 노랑 / 주황 : 정상 동작 중. 사람 없음 / 대기 구역에 사람 있음 / 대기 중인 사람 있음
//   위 색 + 3초마다 빨강 번쩍 : 인원은 세고 있지만 서버 전송이 실패하는 중 (키·인터넷 확인)
#pragma once
#include <Arduino.h>

class StatusLed {
public:
  int pin = -1;
  uint8_t bright = 40;     // 0~255. 얇은 흰 PLA 뒤에서 보이되 눈부시지 않게
  enum Mode { BOOT, CONNECTING, PORTAL, NO_SENSOR, IDLE, PRESENT, WAITING, TEST, OFF };
  Mode mode = BOOT;
  bool alert = false;      // 서버 전송 실패 표시 (정상 동작 색 위에 3초마다 빨강 번쩍)

  void begin(int p, int b) { pin = p; bright = b; write(0, 0, 0); }

  void set(Mode m) { mode = m; }
  void write0() { write(0, 0, 0); }   // 핀을 바꾸기 전에 이전 핀 LED 끄기

  void update() {
    uint32_t t = millis();
    if (t - last < 30) return;
    last = t;
    bool fast = (t / 200) % 2, blink = (t / 400) % 2;
    switch (mode) {
      case BOOT:       col(255, 255, 255); break;
      case CONNECTING: fast ? col(0, 60, 255) : col(0, 0, 0); break;
      case PORTAL: {   // 2초 주기 숨쉬기
        float k = 0.15f + 0.85f * (0.5f - 0.5f * cosf((t % 2000) / 2000.0f * 6.2832f));
        col((uint8_t)(170 * k), 0, (uint8_t)(255 * k)); break;
      }
      case NO_SENSOR:  blink ? col(255, 0, 0) : col(0, 0, 0); break;
      case IDLE: case PRESENT: case WAITING:
        if (alert && (t % 3000) < 200) { col(255, 0, 0); break; }
        if (mode == IDLE) col(0, 255, 0); else if (mode == PRESENT) col(255, 200, 0); else col(255, 80, 0);
        break;
      case TEST: {     // 빨-초-파-흰을 0.7초씩
        int k = (t / 700) % 4;
        if (k == 0) col(255, 0, 0); else if (k == 1) col(0, 255, 0); else if (k == 2) col(0, 0, 255); else col(255, 255, 255);
        break;
      }
      case OFF: col(0, 0, 0); break;
    }
  }

private:
  uint32_t last = 0;
  uint8_t lr = 1, lg = 1, lb = 1;
  void col(uint8_t r, uint8_t g, uint8_t b) {
    r = (uint16_t)r * bright / 255; g = (uint16_t)g * bright / 255; b = (uint16_t)b * bright / 255;
    if (r == lr && g == lg && b == lb) return;   // 같은 색이면 다시 안 씀
    write(r, g, b);
  }
  void write(uint8_t r, uint8_t g, uint8_t b) {
    lr = r; lg = g; lb = b;
    if (pin < 0) { rgbLedWrite(48, r, g, b); rgbLedWrite(38, r, g, b); }   // 핀을 모를 때: 두 후보 모두
    else rgbLedWrite(pin, r, g, b);
  }
};
