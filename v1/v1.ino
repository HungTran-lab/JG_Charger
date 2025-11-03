#include <Arduino.h>
#include <Adafruit_NeoPixel.h>

// ---------------- Pins ------------------
const int PIN_START_BTN = 39;   // input-only
const int PIN_STOP_BTN  = 36;   // input-only (ISR)

const int PIN_SOL_MAIN  = 4;
const int PIN_SOL_AUX1  = 5;
const int PIN_SOL_AUX2  = 15;   // strap pin -> chú ý mức lúc boot
const int PIN_SOL_AUX3  = 17;

const int PIN_PROX1     = 35;   // input-only
const int PIN_PROX2     = 34;   // input-only
const int PIN_PROX3     = 32;   // có thể INPUT_PULLUP
const int PIN_PROX4     = 16;   // digital in

const int PIN_LED_OK    = 2;    // strap pin
const int PIN_LED_NG    = 12;   // strap pin
const int PIN_BUZZER    = 18;

const int ADC1_PIN      = 33;   // ADC1 (OK với Wi-Fi)
const int ADC2_PIN      = 25;   // ADC2 (conflict Wi-Fi)

#define PIN_WS2812B 13
#define NUM_PIXELS 1
Adafruit_NeoPixel WS2812B(NUM_PIXELS, PIN_WS2812B, NEO_GRB + NEO_KHZ800);

// ---------------- Config ----------------
// Ngưỡng spec cho 2 ADC (raw 0..4095) -> chỉnh theo thực tế
const int ADC1_MIN =2300,  ADC1_MAX = 2700;
const int ADC2_MIN = 3800,  ADC2_MAX = 4100;

// PROX active level (true: HIGH là active; false: LOW là active) -> CHỈNH THEO CẢM BIẾN
const bool PROX_ACTIVE_HIGH = true;

// Debounce START
const uint32_t DEBOUNCE_MS       = 50;

// Thời gian chu trình theo yêu cầu:
const uint32_t T_AFTER_MAIN_MS   = 2000; // 2s sau khi bật SOL_MAIN
const uint32_t T_AFTER_AUX_MS    = 2000; // 2s sau khi bật AUX1..3
const uint32_t HOLD_RESULT_MS    = 300;  // giữ OK/NG + WS một lát rồi trả về ban đầu

// (Tùy chọn) lọc STOP cơ bản
const uint32_t STOP_STABLE_MS    = 20;   // yêu cầu mức LOW ổn định >= 20 ms (nếu STOP active-low)
const uint32_t STOP_REARM_MS     = 150;  // chống dội sau khi nhận STOP

// ---------------- State Machine ----------------
enum State {
  ST_IDLE,
  ST_WAIT_AFTER_MAIN,
  ST_WAIT_AFTER_AUX,
  ST_MEASURE_AND_SEND,
  ST_WAIT_PC_RESULT,
  ST_SHOW_RESULT,
};

volatile bool stopEdgeFlag = false; // ISR chỉ set cạnh
uint32_t stopCandidateMs = 0;
uint32_t lastStopAcceptedMs = 0;

State state = ST_IDLE;
uint32_t stateStartMs = 0;

// START button debounce
bool lastStartLevel = true; // giả định có pull-up ngoài, nhấn = LOW
uint32_t lastStartChangeMs = 0;

// UART command buffer
String rxLine;

// ------------ Helpers ------------
void wsSetRGB(uint8_t r, uint8_t g, uint8_t b) {
  WS2812B.setPixelColor(0, WS2812B.Color(r, g, b));
  WS2812B.show();
}
void ledsOff() {
  digitalWrite(PIN_LED_OK, LOW);
  digitalWrite(PIN_LED_NG, LOW);
  wsSetRGB(0, 0, 0);
}
void outputsOff() {
  digitalWrite(PIN_SOL_MAIN, LOW);
  digitalWrite(PIN_SOL_AUX1, LOW);
  digitalWrite(PIN_SOL_AUX2, LOW);
  digitalWrite(PIN_SOL_AUX3, LOW);
}
void drainSerial() {
  // Xả sạch mọi thứ còn tồn trong buffer Serial
  while (Serial.available()) (void)Serial.read();
  rxLine = "";
}
void clearStopFlags() {
  stopEdgeFlag = false;
  stopCandidateMs = 0;
}
void resetSystemToIdle(bool announceSTOP) {
  outputsOff();
  ledsOff();
  drainSerial();      // xóa mọi ký tự vương trong UART để chu kỳ mới sạch
  clearStopFlags();   // xóa cờ STOP
  state = ST_IDLE;
  stateStartMs = millis();
  if (announceSTOP) Serial.println("STOP");
}

bool isActive(bool level) {
  return PROX_ACTIVE_HIGH ? level : !level;
}

void IRAM_ATTR onStopISR() {
  stopEdgeFlag = true; // KHÔNG dùng Serial trong ISR
}

bool checkStopDebounced_ActiveLow() {
  // Nếu wiring STOP của bạn là active-HIGH, đảo logic lại cho phù hợp.
  uint32_t now = millis();
  if (now - lastStopAcceptedMs < STOP_REARM_MS) {
    stopEdgeFlag = false;
    return false;
  }

  if (stopEdgeFlag) {
    stopEdgeFlag = false;
    stopCandidateMs = now;
  }

  if (stopCandidateMs != 0) {
    if (digitalRead(PIN_STOP_BTN) == LOW) { // active-low giả định
      if (now - stopCandidateMs >= STOP_STABLE_MS) {
        lastStopAcceptedMs = now;
        stopCandidateMs = 0;
        return true;
      }
    } else {
      stopCandidateMs = 0; // huỷ candidate do không còn LOW
    }
  }
  return false;
}

// Đọc 2 ADC + 4 PROX và gửi data: x1..x5
void measureAndReport() {
  int adc1 = analogRead(ADC1_PIN);
  int adc2 = analogRead(ADC2_PIN);

  bool inSpec1 = (adc1 >= ADC1_MIN && adc1 <= ADC1_MAX);
  bool inSpec2 = (adc2 >= ADC2_MIN && adc2 <= ADC2_MAX);
  int x1 = (inSpec1 && inSpec2) ? 1 : 0;

  bool s1 = digitalRead(PIN_PROX1);
  bool s2 = digitalRead(PIN_PROX2);
  bool s3 = digitalRead(PIN_PROX3);
  bool s4 = digitalRead(PIN_PROX4);

  int x2 = isActive(s1) ? 1 : 0;
  int x3 = isActive(s2) ? 1 : 0;
  int x4 = isActive(s3) ? 1 : 0;
  int x5 = isActive(s4) ? 1 : 0;

  Serial.printf("data: %d,%d,%d,%d,%d\r\n", x1, x2, x3, x4, x5);
}

void setup() {
  Serial.begin(115200);
  delay(50);

  pinMode(PIN_START_BTN, INPUT);  // cần pull-up ngoài nếu nhấn kéo xuống GND
  pinMode(PIN_STOP_BTN,  INPUT);

  pinMode(PIN_SOL_MAIN, OUTPUT);
  pinMode(PIN_SOL_AUX1, OUTPUT);
  pinMode(PIN_SOL_AUX2, OUTPUT);
  pinMode(PIN_SOL_AUX3, OUTPUT);

  pinMode(PIN_PROX1, INPUT);
  pinMode(PIN_PROX2, INPUT);
  pinMode(PIN_PROX3, INPUT_PULLUP); // tuỳ cảm biến có thể đổi sang INPUT
  pinMode(PIN_PROX4, INPUT);

  pinMode(PIN_LED_OK, OUTPUT);
  pinMode(PIN_LED_NG, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  WS2812B.begin();
  WS2812B.clear();
  WS2812B.show();

  outputsOff();
  ledsOff();

  attachInterrupt(digitalPinToInterrupt(PIN_STOP_BTN), onStopISR, FALLING); // giả định STOP nhấn = LOW

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  state = ST_IDLE;
  stateStartMs = millis();
  drainSerial();
  clearStopFlags();
  lastStartLevel = digitalRead(PIN_START_BTN);
  lastStartChangeMs = millis();
}

void handleStartButton() {
  bool level = digitalRead(PIN_START_BTN);
  if (level != lastStartLevel) {
    uint32_t now = millis();
    if (now - lastStartChangeMs >= DEBOUNCE_MS) {
      lastStartChangeMs = now;
      lastStartLevel = level;

      // nhấn = LOW (giả định)
      if (state == ST_IDLE && level == LOW) {
        // Thông báo START, chuẩn bị chu kỳ mới (xả serial để không dính kí tự cũ)
        drainSerial();
        clearStopFlags();
        Serial.println("START");

        // Bật SOL_MAIN ngay
        digitalWrite(PIN_SOL_MAIN, HIGH);
        wsSetRGB(0, 0, 40); // đang chạy: xanh dương nhạt

        state = ST_WAIT_AFTER_MAIN;
        stateStartMs = now;
      }
    }
  }
}

void loop() {
  // Ưu tiên STOP (lọc mềm)
  if (checkStopDebounced_ActiveLow()) {
    resetSystemToIdle(true); // in "STOP"
    return;
  }

  handleStartButton();

  uint32_t now = millis();

  switch (state) {
    case ST_IDLE:
      // chờ START
      break;

    case ST_WAIT_AFTER_MAIN:
      if (now - stateStartMs >= T_AFTER_MAIN_MS) {
        // Bật AUX1..3
        digitalWrite(PIN_SOL_AUX1, HIGH);
        digitalWrite(PIN_SOL_AUX2, HIGH);
        digitalWrite(PIN_SOL_AUX3, HIGH);

        state = ST_WAIT_AFTER_AUX;
        stateStartMs = now;
      }
      break;

    case ST_WAIT_AFTER_AUX:
      if (now - stateStartMs >= T_AFTER_AUX_MS) {
        state = ST_MEASURE_AND_SEND;
      }
      break;

    case ST_MEASURE_AND_SEND:
      // trước khi gửi, đảm bảo buffer rxLine sạch để chu kỳ mới không ăn nhầm lệnh cũ
      rxLine = "";
      measureAndReport();
      wsSetRGB(20, 20, 0); // chờ PC: vàng
      state = ST_WAIT_PC_RESULT;
      break;

    case ST_WAIT_PC_RESULT: {
      while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
          if (rxLine.length() > 0) {
            String cmd = rxLine;
            rxLine = "";
            cmd.trim(); cmd.toUpperCase();

            if (cmd == "PASS") {
              digitalWrite(PIN_LED_OK, HIGH);
              digitalWrite(PIN_LED_NG, LOW);
              wsSetRGB(0, 40, 0);          // xanh lá
              state = ST_SHOW_RESULT;
              stateStartMs = now;
            } else if (cmd == "FAIL") {
              digitalWrite(PIN_LED_OK, LOW);
              digitalWrite(PIN_LED_NG, HIGH);
              wsSetRGB(40, 0, 0);          // đỏ
              state = ST_SHOW_RESULT;
              stateStartMs = now;
            } else if (cmd == "GET STATE") {
              Serial.printf("state: %d\r\n", (int)state);
            } else {
              // lệnh khác: bỏ qua
            }
          }
        } else {
          rxLine += c;
        }
      }
      break;
    }

    case ST_SHOW_RESULT:
      if (now - stateStartMs >= HOLD_RESULT_MS) {
        // trả về ban đầu và sạch biến/serial
        resetSystemToIdle(false);
      }
      break;
  }
}
