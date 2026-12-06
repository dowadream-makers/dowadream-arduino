// 보드에 달린 RGB LED(WS2812)로 상태 표시. 케이스 정면의 얇은 창으로 비쳐 보이게 하는 용도.
// ESP32-S3-DevKitC-1 은 GPIO48(v1.0) 또는 GPIO38(v1.1). 기본(-1)은 두 핀 모두에 씀. 확인되면 'set ledPin=38' 처럼 고정.
//
//   파랑 깜빡임   : 켜지는 중 / Wi-Fi 연결 중
//   보라 천천히   : 보드 자체 Wi-Fi(Dowadream-Setup) 설정 모드
//   빨강 깜빡임   : 센서 데이터가 안 들어옴 (배선·전원 확인)
//   초록          : 정상, 대기 구역에 사람 없음
//   노랑          : 대기 구역에 사람 있음 (아직 머문 시간 짧음)
//   주황          : 대기 중인 사람 있음 (dwell 초 이상 머묾)
#pragma once
#include <Arduino.h>

class StatusLed {
public:
  int pin = -1;
  uint8_t bright = 40;     // 0~255. 얇은 흰 PLA 뒤에서 보이되 눈부시지 않게
  enum Mode { BOOT, PORTAL, NO_SENSOR, IDLE, PRESENT, WAITING, TEST, OFF };
  Mode mode = BOOT;

  void begin(int p, int b) { pin = p; bright = b; write(0, 0, 0); }

  void set(Mode m) { mode = m; }
  void write0() { write(0, 0, 0); }   // 핀을 바꾸기 전에 이전 핀 LED 끄기

  void update() {
    uint32_t t = millis();
    if (t - last < 40) return;
    last = t;
    bool blink = (t / 400) % 2, slow = (t / 1000) % 2;
    switch (mode) {
      case BOOT:      blink ? col(0, 0, 255) : col(0, 0, 0); break;
      case PORTAL:    slow  ? col(160, 0, 255) : col(20, 0, 40); break;
      case NO_SENSOR: blink ? col(255, 0, 0) : col(0, 0, 0); break;
      case IDLE:      col(0, 255, 0); break;
      case PRESENT:   col(255, 200, 0); break;
      case WAITING:   col(255, 80, 0); break;
      case TEST: {    // 빨-초-파-흰을 0.7초씩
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
