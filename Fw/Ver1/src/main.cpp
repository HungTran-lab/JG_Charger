// Ver3.1b — 12/Oct — In dữ liệu dạng cờ NG (1=NG, 0=OK) cho 4 sensor + 2 ADC
#include <Arduino.h>
#include <Wire.h>
#include <Ticker.h>
#include "PCF8574.h"
#include "pins.h"
#include "config.h"

#ifndef PCF8574_IN_ADDR
#define PCF8574_IN_ADDR  0x22
#endif
#ifndef PCF8574_OUT_ADDR
#define PCF8574_OUT_ADDR 0x24
#endif

PCF8574 outputs(PCF8574_OUT_ADDR, SDA_PIN, SCL_PIN);
PCF8574 inputs (PCF8574_IN_ADDR,  SDA_PIN, SCL_PIN);

// INPUT: P0=Enable (1: WAIT/RESET, 0: chạy), P1..P4 = 4 sensor (active LOW)
#define ENABLE_PIN     0
#define SENSOR_START   1
#define SENSOR_COUNT   4

// OUTPUT (active LOW: LOW=ON)
#define OUT_SOLENOID   0
#define OUT_LED_OK     1
#define OUT_LED_NG     2
#define OUT_BUZZER     3

inline void outOn(uint8_t ch)  { outputs.digitalWrite(ch, LOW); }
inline void outOff(uint8_t ch) { outputs.digitalWrite(ch, HIGH); }

void BuzzerOff() { outOff(OUT_BUZZER); }
Ticker buzzerOffTicker(BuzzerOff, 1000, 1, MILLIS);
void buzz1s() { outOn(OUT_BUZZER); buzzerOffTicker.stop(); buzzerOffTicker.start(); }

// ---- đọc 4 sensor (active LOW) ----
bool checkSensorsOK(int sensors[SENSOR_COUNT]) {
  bool ok = true;
  for (int i = 0; i < SENSOR_COUNT; i++) {
    int pin = SENSOR_START + i;
    sensors[i] = inputs.digitalRead(pin);      // raw: 0=LOW, 1=HIGH
    if (sensors[i] != LOW) ok = false;         // LOW mới OK
  }
  return ok;
}

// ---- kiểm tra 2 ADC (ngưỡng riêng trong config.h) ----
bool checkAdcStatus(int &adc1, int &adc2, int &adc1_status, int &adc2_status) {
  adc1 = analogRead(ANALOG1);
  adc2 = analogRead(ANALOG2);
  // adc*_status: 0=OK, 1=NG
  adc1_status = (adc1 < ADC1_MIN || adc1 > ADC1_MAX) ? 1 : 0;
  adc2_status = (adc2 < ADC2_MIN || adc2 > ADC2_MAX) ? 1 : 0;
  return (adc1_status == 0 && adc2_status == 0);
}

// ---- IN DÒNG KẾT QUẢ: luôn in cờ NG (1=NG, 0=OK) ----
void printNgFlagsLine(const char* label, int sensors_raw[SENSOR_COUNT], int adc1_status, int adc2_status) {
  // chuyển raw sensor (0=LOW OK, 1=HIGH NG) -> cờ NG (0/1)
  int s_ng[SENSOR_COUNT];
  for (int i = 0; i < SENSOR_COUNT; i++) {
    s_ng[i] = (sensors_raw[i] == LOW) ? 0 : 1;   // LOW -> 0(OK), HIGH -> 1(NG)
  }

  Serial.print(label);           // "OK" hoặc "NG"
  Serial.print(":data=");
  for (int i = 0; i < SENSOR_COUNT; i++) {
    Serial.print(s_ng[i]);
    Serial.print(",");
  }
  Serial.print(adc1_status);     // đã là 0/1 theo NG
  Serial.print(",");
  Serial.println(adc2_status);
  // Ví dụ NG:  NG:data=0,1,0,1,0,1
  // Ví dụ OK:  OK:data=0,0,0,0,0,0
}

enum RunState { ST_WAITING, ST_ARMED, ST_SOLENOID_ON, ST_DONE };
RunState runState = ST_WAITING;
unsigned long stateTs = 0;
int lastEnable = 1;   // giả định khởi đầu: Enable=1

void resetSystemToWaiting() {
  outOff(OUT_LED_OK);
  outOff(OUT_LED_NG);
  outOff(OUT_SOLENOID);
  BuzzerOff();
  buzzerOffTicker.stop();
  runState = ST_WAITING;
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  Wire.begin(SDA_PIN, SCL_PIN);

  outputs.begin();
  for (int i = 0; i < 8; i++) { outputs.pinMode(i, OUTPUT); outOff(i); }

  inputs.begin();
  for (int i = 0; i < 8; i++) { inputs.pinMode(i, INPUT); }

  resetSystemToWaiting();
  Serial.println("KC868-A8S Charger Base (Ver3.1b)");
}

void loop() {
  buzzerOffTicker.update();

  int en = inputs.digitalRead(ENABLE_PIN);

  // Enable=1: reset & dừng (không in "Waiting")
  if (en == HIGH) {
    if (lastEnable == LOW || runState != ST_WAITING) {
      resetSystemToWaiting();
    }
    lastEnable = HIGH;
    return;
  }

  // Enable=0: chạy chu trình
  if (lastEnable == HIGH) {
    // chuyển từ 1->0: vũ trang chu trình
    runState = ST_ARMED;
    stateTs = millis();
  }
  lastEnable = LOW;

  unsigned long now = millis();

  switch (runState) {
    case ST_WAITING:
      break;

    case ST_ARMED:
      // sau 3s bật Solenoid
      if (now - stateTs >= 3000UL) {
        outOn(OUT_SOLENOID);
        runState = ST_SOLENOID_ON;
        stateTs = now; // mốc mới để đếm 2s
      }
      break;

    case ST_SOLENOID_ON:
      // sau 2s: kiểm tra sensor + ADC, in kết quả (cờ NG), Solenoid OFF, xác nhận OK/NG
      if (now - stateTs >= 2000UL) {
        int sensors[SENSOR_COUNT];
        int adc1=0, adc2=0, adc1_status=1, adc2_status=1;

        bool sensorsOK = checkSensorsOK(sensors);
        bool adcOK = checkAdcStatus(adc1, adc2, adc1_status, adc2_status);
        bool allOK = sensorsOK && adcOK;

        outOff(OUT_SOLENOID);  // tắt Solenoid

        if (allOK) {
          // In tất cả là 0 (OK)
          printNgFlagsLine("OK", sensors, adc1_status, adc2_status);
          outOn(OUT_LED_OK);
          outOff(OUT_LED_NG);
          BuzzerOff();
          buzzerOffTicker.stop();
        } else {
          // In với 1 ở những vị trí NG
          printNgFlagsLine("NG", sensors, adc1_status, adc2_status);
          outOff(OUT_LED_OK);
          outOn(OUT_LED_NG);
          buzz1s(); // buzzer 1s
        }

        runState = ST_DONE;
      }
      break;

    case ST_DONE:
      // chờ Enable=1 để reset, rồi 0 để chạy lại
      break;
  }
}
