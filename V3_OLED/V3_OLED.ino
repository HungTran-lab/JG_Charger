/*
Tested and OK

Add OLED
*/

#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <Wire.h>
#include <Adafruit_SSD1306.h>

// ================= I2C =================
#define SDA_PIN 19
#define SCL_PIN 21
#define I2C_FREQ 400000

// ================= OLED =================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
#define OLED_ADDR     0x3C

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
bool oled_ok = false;


// ==== OLED layout ====================
#define OLED_TEXT_SIZE        2
#define OLED_LINE1_Y          3
#define OLED_LINE2_EXTRA_GAP  15   // tăng nếu muốn xa hơn (8–14)
static inline int16_t OLED_LINE2_Y() {
  return OLED_LINE1_Y + (8 * OLED_TEXT_SIZE) + OLED_LINE2_EXTRA_GAP;
}

// Bộ đệm nội dung OLED 2 dòng
String oledLine1 = "";
String oledLine2 = "";

// ---------------- Pins ------------------
const int PIN_START_BTN = 39;   // input-only
const int PIN_STOP_BTN  = 36;   // input-only (ISR)

const int PIN_SOL_MAIN  = 4;
const int PIN_SOL_AUX1  = 5;
const int PIN_SOL_AUX2  = 15;   // strap pin -> chú ý mức lúc boot
const int PIN_SOL_AUX3  = 17;

const int PIN_PROX1     = 35;   // input-only
const int PIN_PROX2     = 34;   // input-only
const int PIN_PROX3     = 26;   // có thể INPUT_PULLUP
const int PIN_PROX4     = 16;   // digital in

const int PIN_LED_OK    = 2;    // strap pin
const int PIN_LED_NG    = 12;   // strap pin
const int PIN_BUZZER    = 18;

const int ADC1_PIN      = 33;   // ADC1 (OK với Wi-Fi)
const int ADC2_PIN      = 25;   // ADC2 (conflict Wi-Fi)

#define PIN_WS2812B 13
#define NUM_PIXELS 1
Adafruit_NeoPixel WS2812B(NUM_PIXELS, PIN_WS2812B, NEO_GRB + NEO_KHZ800);

//-------------------Waiting time from PC-----------------------
const uint32_t MAX_WAIT_PC_MS   = 8000; // thời gian tối đa chờ PC phản hồi


// ---------------- Config ----------------
// Ngưỡng spec cho 2 ADC (raw 0..4095) -> CHỈNH THEO THỰC TẾ
// Ngưỡng spec cho 2 ADC (raw 0..4095) -> chỉnh theo thực tế
const int ADC1_MIN =2300,  ADC1_MAX = 2700;
const int ADC2_MIN = 3800,  ADC2_MAX = 4100;

// PROX active level (true: HIGH là active; false: LOW là active) -> CHỈNH THEO CẢM BIẾN
const bool PROX_ACTIVE_HIGH = true;

// Debounce START
const uint32_t DEBOUNCE_MS       = 50;

// Thời gian chu trình:
const uint32_t T_AFTER_MAIN_MS   = 2000; // 2s sau khi bật SOL_MAIN
const uint32_t T_AFTER_AUX_MS    = 2000; // 2s sau khi bật AUX1..3
const uint32_t HOLD_RESULT_MS    = 300;  // giữ OK/NG ngắn, WS giữ lâu đến START/STOP sau

// Lọc STOP (nếu STOP active-low)
const uint32_t STOP_STABLE_MS    = 20;   // yêu cầu mức LOW ổn định >= 20 ms
const uint32_t STOP_REARM_MS     = 150;  // chống dội sau khi nhận STOP

// ---------------- State Machine ----------------
enum State {
  ST_IDLE,
  ST_WAIT_AFTER_MAIN,
  ST_WAIT_AFTER_AUX,
  ST_MEASURE_AND_SEND,
  ST_WAIT_PC_RESULT,
  ST_SHOW_RESULT,   // hiển thị OK/NG ngắn; WS giữ màu (sticky)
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

// WS “sticky” sau PASS/FAIL
bool resultSticky = false;

// ---- OLED helpers ----
void renderOLED() 
{
  if (!oled_ok) return;
  display.clearDisplay();
  display.setTextSize(OLED_TEXT_SIZE);
  display.setTextColor(SSD1306_WHITE);
  display.setTextWrap(false);

  if (oledLine1.length()) {
    display.setCursor(0, OLED_LINE1_Y);
    display.println(oledLine1);
  }
  if (oledLine2.length()) {
    display.setCursor(0, OLED_LINE2_Y());
    display.println(oledLine2);
  }
  display.display();
}
void setOLED(const String& s1, const String& s2="") { oledLine1 = s1; oledLine2 = s2; renderOLED(); }
void setOLEDLine1(const String& s1) { oledLine1 = s1; renderOLED(); }
void setOLEDLine2(const String& s2) { oledLine2 = s2; renderOLED(); }


// ------------ Helpers ------------
void wsSetRGB(uint8_t r, uint8_t g, uint8_t b) {
  WS2812B.setPixelColor(0, WS2812B.Color(r, g, b));
  WS2812B.show();
}

void setResultWS(uint8_t r, uint8_t g, uint8_t b) {
  wsSetRGB(r, g, b);
  resultSticky = true;
}

void clearResultWS() {
  wsSetRGB(0, 0, 0);
  resultSticky = false;
}

void ledsPanelOff() {
  digitalWrite(PIN_LED_OK, LOW);
  digitalWrite(PIN_LED_NG, LOW);
}

void outputsOff() {
  digitalWrite(PIN_SOL_MAIN, LOW);
  digitalWrite(PIN_SOL_AUX1, LOW);
  digitalWrite(PIN_SOL_AUX2, LOW);
  digitalWrite(PIN_SOL_AUX3, LOW);
}

void drainSerial() {
  while (Serial.available()) (void)Serial.read();
  rxLine = "";
}

void clearStopFlags() {
  stopEdgeFlag = false;
  stopCandidateMs = 0;
}

void resetToIdle_noClearWS() 
{
  outputsOff();
  ledsPanelOff(); // tắt OK/NG; KHÔNG tắt WS vì cần giữ màu sticky
  wsSetRGB(0, 0, 0);digitalWrite(PIN_BUZZER, LOW);
  drainSerial();      
  clearStopFlags();   
  state = ST_IDLE;
  stateStartMs = millis(); setOLED("READY", "");
}

bool isActive(bool level) 
{
  return PROX_ACTIVE_HIGH ? level : !level;
}

void IRAM_ATTR onStopISR() 
{
  stopEdgeFlag = true; // KHÔNG dùng Serial trong ISR
}

bool checkStopDebounced_ActiveLow() 
{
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
    if (digitalRead(PIN_STOP_BTN) == LOW) { // active-low
      if (now - stopCandidateMs >= STOP_STABLE_MS) {
        lastStopAcceptedMs = now;
        stopCandidateMs = 0;
        return true;
      }
    } else {
      stopCandidateMs = 0; // huỷ candidate
    }
  }
  return false;
}

// Đọc 2 ADC + 4 PROX và gửi data: x1..x5
void measureAndReport() 
{

  const int N = 10;   // số lần đọc để lấy trung bình
  long adc1_sum = 0, adc2_sum = 0;
  int prox1_cnt = 0, prox2_cnt = 0, prox3_cnt = 0, prox4_cnt = 0;

  for (int i = 0; i < N; i++) 
  {
    adc1_sum += analogRead(ADC1_PIN);
    adc2_sum += analogRead(ADC2_PIN);

    if (isActive(digitalRead(PIN_PROX1))) prox1_cnt++;
    if (isActive(digitalRead(PIN_PROX2))) prox2_cnt++;
    if (isActive(digitalRead(PIN_PROX3))) prox3_cnt++;
    if (isActive(digitalRead(PIN_PROX4))) prox4_cnt++;

    delay(2); // delay ngắn để các lần đọc cách nhau, giảm nhiễu
  }

  int adc1 = adc1_sum / N;
  int adc2 = adc2_sum / N;

  bool inSpec1 = (adc1 >= ADC1_MIN && adc1 <= ADC1_MAX);
  bool inSpec2 = (adc2 >= ADC2_MIN && adc2 <= ADC2_MAX);
  int x1 = (inSpec1 && inSpec2) ? 1 : 0;

  int x2 = (prox1_cnt >= (N/2)) ? 1 : 0;
  int x3 = (prox2_cnt >= (N/2)) ? 1 : 0;
  int x4 = (prox3_cnt >= (N/2)) ? 1 : 0;
  int x5 = (prox4_cnt >= (N/2)) ? 1 : 0;

  Serial.printf("data: %d,%d,%d,%d,%d\r\n", x1, x2, x3, x4, x5);
if (oled_ok) 
{
  // Dòng 1: dữ liệu nhị phân đã tính
  String l2 = "D:" + String(x1) + "," + String(x2) + "," + String(x3) + "," + String(x4) + "," + String(x5);
  // Dòng 2: giá trị ADC trung bình
  String l1 = "A1:" + String(adc1) + " A2:" + String(adc2);
  setOLED(l1, l2);
}

}

void setup() 
{
  Serial.begin(115200);
  delay(50);

  Wire.begin(SDA_PIN, SCL_PIN, I2C_FREQ);
  delay(10);

  if (display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    oled_ok = true;
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    setOLED("READY");
  }


  pinMode(PIN_START_BTN, INPUT);  // cần pull-up ngoài nếu nhấn kéo xuống GND
  pinMode(PIN_STOP_BTN,  INPUT);

  pinMode(PIN_SOL_MAIN, OUTPUT);
  pinMode(PIN_SOL_AUX1, OUTPUT);
  pinMode(PIN_SOL_AUX2, OUTPUT);
  pinMode(PIN_SOL_AUX3, OUTPUT);

  pinMode(PIN_PROX1, INPUT);
  pinMode(PIN_PROX2, INPUT);
  pinMode(PIN_PROX3, INPUT_PULLUP); // tuỳ cảm biến
  pinMode(PIN_PROX4, INPUT);

  pinMode(PIN_LED_OK, OUTPUT);
  pinMode(PIN_LED_NG, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  WS2812B.begin();
  WS2812B.clear();
  WS2812B.show();

  outputsOff();
  ledsPanelOff();
  clearResultWS();   // khởi động: WS tắt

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

void handleStartButton() 
{
  bool level = digitalRead(PIN_START_BTN);
  if (level != lastStartLevel) {
    uint32_t now = millis();
    if (now - lastStartChangeMs >= DEBOUNCE_MS) {
      lastStartChangeMs = now;
      lastStartLevel = level;

      // nhấn = LOW (giả định)
      if (state == ST_IDLE && level == LOW) {
        // Chu kỳ mới: nếu đang giữ màu WS từ chu kỳ trước -> xóa WS
        if (resultSticky) clearResultWS();

        drainSerial();
        clearStopFlags();
        Serial.println("START");

        // Bật SOL_MAIN ngay
        digitalWrite(PIN_SOL_MAIN, HIGH);
        // Màu chạy (không “sticky”)
        wsSetRGB(0, 0, 255); setOLED("RUNNING", "MAIN ON");

        state = ST_WAIT_AFTER_MAIN;
        stateStartMs = now;
      }
    }
  }
}

void loop() 
{
//-------------STOP-----------------------------
  if (checkStopDebounced_ActiveLow()) 
  {
    // Nếu đang giữ màu WS từ chu kỳ trước hoặc hiện tại -> xóa WS theo yêu cầu
    if (resultSticky) clearResultWS();
    resetToIdle_noClearWS(); // không tắt WS ở đây vì đã clear ở trên nếu cần
    Serial.println("STOP"); setOLED("STOP", "");
    return;
  }
//-------------START----------------------------
  handleStartButton();

  uint32_t now = millis();

  switch (state) 
  {
    case ST_IDLE:
      // chờ START
      break;

    case ST_WAIT_AFTER_MAIN:
      if (now - stateStartMs >= T_AFTER_MAIN_MS) 
      {
        // Bật AUX1..3
        digitalWrite(PIN_SOL_AUX1, HIGH);
        digitalWrite(PIN_SOL_AUX2, HIGH);
        digitalWrite(PIN_SOL_AUX3, HIGH);

        setOLEDLine2("AUX ON");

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
      rxLine = "";          // sạch buffer dòng trước khi đợi PC
      measureAndReport();
      // Màu “chờ PC”: vàng nhạt (không sticky)
      wsSetRGB(255, 255, 0);  setOLEDLine1("WAIT PC");   
      state = ST_WAIT_PC_RESULT;
      break;

    case ST_WAIT_PC_RESULT: 
    {
      while (Serial.available()) 
      {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') 
        {
          if (rxLine.length() > 0) 
          {
            String cmd = rxLine;
            rxLine = "";
            cmd.trim(); cmd.toUpperCase();

            if (cmd == "PASS") 
            {
              digitalWrite(PIN_LED_OK, HIGH);
              digitalWrite(PIN_LED_NG, LOW);
              setResultWS(0, 255, 0);   // WS xanh lá (sticky)
              state = ST_SHOW_RESULT;
              stateStartMs = now;
                setOLEDLine2("PASS");
            }
             else if (cmd == "FAIL") 
             {
              digitalWrite(PIN_LED_OK, LOW);
              digitalWrite(PIN_LED_NG, HIGH);digitalWrite(PIN_BUZZER, HIGH);
              setResultWS(255, 0, 0);   // WS đỏ (sticky)
              state = ST_SHOW_RESULT;
              stateStartMs = now;   setOLEDLine2("FAIL");
            } else if (cmd == "GET STATE") {
              Serial.printf("state: %d\r\n", (int)state);
            } else {
              // lệnh khác: bỏ qua
            }
          }
        }
         else 
         {
          rxLine += c;
        }
      }

      //----------------
      if (millis() - stateStartMs >= MAX_WAIT_PC_MS) 
      {
        Serial.println("TIMEOUT");
        digitalWrite(PIN_BUZZER, LOW);
        outputsOff(); setResultWS(255, 0, 0);  
        ledsPanelOff();   setOLED("TIMEOUT", "");
        drainSerial();
        clearStopFlags();
        state = ST_IDLE;
        stateStartMs = millis();

      }
      //-------------------
      break;
    }

    case ST_SHOW_RESULT:
      if (now - stateStartMs >= HOLD_RESULT_MS) {
        // Trả về IDLE nhưng KHÔNG xoá WS để giữ màu sticky
        outputsOff();
        ledsPanelOff();  // tắt OK/NG, chỉ WS giữ
        drainSerial();   // sạch UART để chu kỳ mới không dính lệnh cũ
        clearStopFlags();
        state = ST_IDLE;
        stateStartMs = now;
      }
      break;
  }
}
