// ===================== ESP32 Pipe Tester (stable multi-cycle) =====================
// Pins:
//   START=39, STOP=36 (interrupt)
//   SOL_MAIN=4, AUX1=5, AUX2=15, AUX3=17
//   PROX1=35, PROX2=34, PROX3=32, PROX4=13
//   LED_OK=2, LED_NG=12, BUZZER=18
//   ADC1=33 (~2.00V target), ADC2=25 (~3.30V target; ADC2 blocks if Wi-Fi used)
//
// Flow:
//   START(edge) -> SOL_MAIN ON -> wait 2s -> AUX1..3 ON -> measure ADC & 4 sensors
//   -> send "data:,x1,s1,s2,s3,s4" (x1=1 if ADC1≈2.00V & ADC2≈3.30V within ±0.10V)
//   -> HOLD actuators ON until PASS/FAIL (from PC) or TIMEOUT
//   PASS -> LED_OK, reset all to IDLE; FAIL -> LED_NG, reset all to IDLE
//   STOP (interrupt) -> print "STOP", reset all to IDLE
//
// Fixes for multi-cycle:
// - Start edge with startLock to require release before next cycle
// - Full reset of timers/flags on PASS/FAIL/TIMEOUT/STOP
#include <Adafruit_NeoPixel.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

// ---------------- Config ----------------
#define DELAY_AFTER_MAIN_MS   2000
#define DEBOUNCE_MS           40
#define DECISION_TIMEOUT_S    10

// ================= I2C =================
#define SDA_PIN 19
#define SCL_PIN 21
#define I2C_FREQ 400000

// ================= WS2812B =================
#define PIN_WS2812B 13
#define NUM_PIXELS 1
Adafruit_NeoPixel WS2812B(NUM_PIXELS, PIN_WS2812B, NEO_GRB + NEO_KHZ800);

bool SOL_ACTIVE_HIGH = true;
bool BTN_ACTIVE_LOW  = true;   // button to GND -> LOW = pressed
bool SENS_ACTIVE_LOW = false;  // sensor HIGH = active (data=1)

// ---------------- Pins ------------------
const int PIN_START_BTN = 39;   // input-only (no internal pullups)
const int PIN_STOP_BTN  = 36;   // input-only (ISR)

const int PIN_SOL_MAIN  = 4;     // MAIN
const int PIN_SOL_AUX1  = 5;    // 3 SCREW 1 BÊN
const int PIN_SOL_AUX2  = 15;   // 1 SCREW 1 BÊN
const int PIN_SOL_AUX3  = 17;   // JACK DC

const int PIN_PROX1     = 35;   // input-only    BUTTON    1,1,0,1
const int PIN_PROX2     = 34;   // input-only    BUTTON
const int PIN_PROX3     = 32;   // has pullup    ADC
const int PIN_PROX4     = 16;   // has pullup    IR

const int PIN_LED_OK    = 2;
const int PIN_LED_NG    = 12;
const int PIN_BUZZER    = 18;

const int ADC1_PIN      = 33;   // ADC1 (OK with Wi-Fi)
const int ADC2_PIN      = 25;   // ADC2 (conflicts with Wi-Fi)

// ---------------- ADC Targets -----------
const float ADC1_TARGET_V = 2.50f;
const float ADC2_TARGET_V = 4.00f;
const float ADC_TOL_V     = 0.30f;

// ---------------- State -----------------
enum State { IDLE, STEP_MAIN_ON, WAIT_2S, STEP_AUX_ON, MEASURE, SEND_TO_PC, WAIT_PC_DECISION };
State state = IDLE;

unsigned long tMark = 0;

// Start button handling
unsigned long lastSampleStart = 0;
bool startStable = false;
bool startLock = false;  // <- must release before next cycle

// STOP interrupt flags
volatile bool stopRequested = false;
volatile bool stopPrintLatch = false;
volatile unsigned long stopIsrTime = 0;
const unsigned long STOP_ISR_GUARD_US = 30000;

// Measurement cache
bool last_adc_ok = false;
bool last_s1=false, last_s2=false, last_s3=false, last_s4=false;

// Timeout
unsigned long decisionStartMs = 0;

void ws_off()   { WS2812B.setPixelColor(0, WS2812B.Color(0,0,0));   WS2812B.show(); }
void ws_green() { WS2812B.setPixelColor(0, WS2812B.Color(0,255,0)); WS2812B.show(); }
void ws_red()   { WS2812B.setPixelColor(0, WS2812B.Color(255,0,0)); WS2812B.show(); }

// ---------------- Helpers ----------------
inline bool rawRead(int pin){ return digitalRead(pin); }
inline bool isPressedLevel(bool level){ return BTN_ACTIVE_LOW ? (level==LOW) : (level==HIGH); }
inline void solWrite(int pin, bool on){
  digitalWrite(pin, (SOL_ACTIVE_HIGH ? (on?HIGH:LOW) : (on?LOW:HIGH)));
}
inline void allSolOff()
{
  solWrite(PIN_SOL_MAIN, false);
  solWrite(PIN_SOL_AUX1, false);
  solWrite(PIN_SOL_AUX2, false);
  solWrite(PIN_SOL_AUX3, false);
}
inline bool sensActivePin(int pin){
  int lv = digitalRead(pin);
  return SENS_ACTIVE_LOW ? (lv==LOW) : (lv==HIGH);
}
inline void showOK(){ digitalWrite(PIN_LED_OK, HIGH); digitalWrite(PIN_LED_NG, LOW); ws_green(); }
inline void showNG(){ digitalWrite(PIN_LED_OK, LOW);  digitalWrite(PIN_LED_NG, HIGH);ws_red(); }
inline void clearLED(){ digitalWrite(PIN_LED_OK, LOW); digitalWrite(PIN_LED_NG, LOW); }

void fullResetToIdle()
{
  allSolOff();
  digitalWrite(PIN_BUZZER, LOW);
  clearLED();
  decisionStartMs = 0;
  // keep startLock until button released in IDLE (see below)
   startLock = false;
  state = IDLE;
}

// ---------------- STOP ISR ---------------
void IRAM_ATTR isrStop()
{
  unsigned long nowUs = micros();
  if (nowUs - stopIsrTime >= STOP_ISR_GUARD_US){
    stopRequested  = true;
    stopPrintLatch = true;
    stopIsrTime    = nowUs;
  }
}

// ---------------- Serial commands --------
String rxLine = "";
void handleSerialCommands()
{
   while (Serial.available()) 
  {
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (!line.length()) continue;

    String lower = line; lower.toLowerCase();
        // PASS / FAIL
    if (lower == "pass") { showOK(); Serial.println("Ack:PASS"); continue; }
    if (lower == "fail") { showNG(); Serial.println("Ack:FAIL"); continue; }

    Serial.print("Unknown cmd: "); Serial.println(line);
  }
}

// ---------------- Setup ------------------
void setup()
{
  Serial.begin(115200);
  delay(50);
  Serial.println("\nESP32 Pipe Tester booting...");

    WS2812B.begin(); ws_off();

  pinMode(PIN_START_BTN, INPUT); // external pull-up if needed
  pinMode(PIN_STOP_BTN,  INPUT);

  pinMode(PIN_SOL_MAIN, OUTPUT);
  pinMode(PIN_SOL_AUX1, OUTPUT);
  pinMode(PIN_SOL_AUX2, OUTPUT);
  pinMode(PIN_SOL_AUX3, OUTPUT);

  pinMode(PIN_PROX1, INPUT);
  pinMode(PIN_PROX2, INPUT);
  pinMode(PIN_PROX3, INPUT_PULLUP);
  pinMode(PIN_PROX4, INPUT_PULLUP);

  pinMode(PIN_LED_OK, OUTPUT);
  pinMode(PIN_LED_NG, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT); digitalWrite(PIN_BUZZER, LOW);

  analogSetPinAttenuation(ADC1_PIN, ADC_11db);
  analogSetPinAttenuation(ADC2_PIN, ADC_11db);

  allSolOff();
  clearLED();

  attachInterrupt(digitalPinToInterrupt(PIN_STOP_BTN),
                  isrStop,
                  BTN_ACTIVE_LOW ? FALLING : RISING);

  Serial.println("Ready (IDLE).");
}

// ---------------- Loop -------------------
void loop()
{
  unsigned long now = millis();

  // Print STOP from ISR
  if (stopPrintLatch){
    Serial.println("STOP");
    stopPrintLatch=false;
  }
  // Hard stop
  if (stopRequested){
    fullResetToIdle();
    stopRequested=false;
  }

  // Always listen to PC commands
  handleSerialCommands();

  // --------- START button: edge + lock ----------
  static bool lastSampledLevel = HIGH; // arbitrary init
  if (now - lastSampleStart >= DEBOUNCE_MS){
    lastSampleStart = now;
    bool level = rawRead(PIN_START_BTN);
    bool pressed = isPressedLevel(level);

    // release lock when button is NOT pressed (only in IDLE)
    if (state==IDLE && !pressed){
      startLock = false;
    }

    // detect press edge & lock
    bool prevPressed = isPressedLevel(lastSampledLevel);
    if (!prevPressed && pressed && !startLock){
      Serial.println("START");
      startLock = true;      // lock until released in IDLE
      // Only trigger start if we're truly in IDLE
      if (state==IDLE){
        clearLED();
        solWrite(PIN_SOL_MAIN, true);
        tMark = now;
        state = STEP_MAIN_ON;
      }
    }
    lastSampledLevel = level;
  }

  // --------------- FSM -------------------
  switch(state){
    case IDLE:
      // do nothing; wait for Start edge (handled above)
      break;

    case STEP_MAIN_ON:
      state = WAIT_2S;
      break;

    case WAIT_2S:
      if (now - tMark >= DELAY_AFTER_MAIN_MS){
        solWrite(PIN_SOL_AUX1, true);
        solWrite(PIN_SOL_AUX2, true);
        solWrite(PIN_SOL_AUX3, true);
        state = STEP_AUX_ON;
      }
      break;

    case STEP_AUX_ON:
      state = MEASURE;
      break;

    case MEASURE:{
      // ADC
      int mv1 = analogRead(ADC1_PIN);    //2524
      int mv2 = analogRead(ADC2_PIN);   //4095
      float v1 = mv1/1000.0f;
      // Serial.println(v1);
      float v2 = mv2/1000.0f;                          
      // Serial.println(v2);

      bool adc1_ok = (fabsf(v1 - ADC1_TARGET_V) <= ADC_TOL_V);
      bool adc2_ok = (fabsf(v2 - ADC2_TARGET_V) <= ADC_TOL_V);
      last_adc_ok  = adc1_ok && adc2_ok;
      // Serial.println(last_adc_ok);
      // Sensors
      last_s1 = sensActivePin(PIN_PROX1);
      last_s2 = sensActivePin(PIN_PROX2);
      last_s3 = sensActivePin(PIN_PROX3);
      last_s4 = sensActivePin(PIN_PROX4);

      // KEEP actuators ON while waiting for PC decision
      state = SEND_TO_PC;
    } break;

    case SEND_TO_PC:{
      Serial.print("Data:");
      Serial.print(last_adc_ok ? 1 : 0); Serial.print(",");
      Serial.print(last_s1 ? 1 : 0);     Serial.print(",");
      Serial.print(last_s2 ? 1 : 0);     Serial.print(",");
      Serial.print(last_s3 ? 1 : 0);     Serial.print(",");
      Serial.println(last_s4 ? 1 : 0);

      decisionStartMs = now;
      state = WAIT_PC_DECISION;
    } break;

    case WAIT_PC_DECISION:
      if (millis() - decisionStartMs >= (unsigned long)DECISION_TIMEOUT_S * 1000UL){
        Serial.println("TIMEOUT");
        fullResetToIdle();
      }
      break;
  }
}
