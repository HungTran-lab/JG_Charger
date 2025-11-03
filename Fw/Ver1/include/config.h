#ifndef CONFIG_H
#define CONFIG_H

// Serial
#define SERIAL_BAUD     115200

// Delay time
#define RELAY_DELAY_MS  200
#define LOOP_DELAY_MS   2000


#ifndef ADC1_MIN
  #define ADC1_MIN 2900   // ví dụ
#endif
#ifndef ADC1_MAX
  #define ADC1_MAX 3200   // ví dụ
#endif

#ifndef ADC2_MIN
  #define ADC2_MIN 2400   // ví dụ
#endif
#ifndef ADC2_MAX
  #define ADC2_MAX 2700   // ví dụ
#endif

#define STABLE_REQUIRED 5     // cần ổn định 5 lần
#define CHECK_INTERVAL 100    // ms, chu kỳ đọc

// Debug mode
#define DEBUG true   // đặt false nếu không muốn in Serial

#if DEBUG
  #define DBG_PRINT(x)  Serial.print(x)
  #define DBG_PRINTLN(x) Serial.println(x)
#else
  #define DBG_PRINT(x)
  #define DBG_PRINTLN(x)
#endif

#endif
