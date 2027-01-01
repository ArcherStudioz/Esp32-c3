// 7-pin charlieplexed speaker display on ESP32-C3 Super Mini
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include "soc/gpio_reg.h"
#include "page.h"

// Display pin 1..7 (each through its own resistor)
const uint8_t PINS[7] = {7, 6, 5, 4, 3, 1, 0};
const uint32_t ALL_MASK = (1<<0)|(1<<1)|(1<<3)|(1<<4)|(1<<5)|(1<<6)|(1<<7);

// Element codes: 0 none, 1-28 digit segments (A..G x 4), 29 colon, 30 dot,
// 31 TF, 32 USB, 33 FM, 34 AUX, 35 battery full, 36 battery low
uint8_t codes[42];            // which element each LED (pin pair) is

volatile uint8_t lit[42];     // LEDs that are on now
volatile uint8_t litCount = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
hw_timer_t *timer;
WebServer server(80);
Preferences prefs;

enum Mode { CLOCK, NUMBER, ALL_ON, SCAN, AUTO };
Mode mode = CLOCK;
int scanStep = 0, number = 0;
uint8_t icons = 0;            // bit0 TF, 1 USB, 2 FM, 3 AUX, 4 full, 5 low
long timeOffset = -1;         // seconds, -1 = not set yet

// LED i: anode = i/6, cathode = the i%6-th of the other pins
void IRAM_ATTR refresh() {
  static uint8_t slot = 0;
  REG_WRITE(GPIO_ENABLE_W1TC_REG, ALL_MASK);      // all floating
  portENTER_CRITICAL_ISR(&mux);
  uint8_t n = litCount;
  uint8_t total = n < 12 ? 12 : n;                // steady brightness
  if (mode == SCAN || mode == AUTO) total = 1;    // full brightness for testing
  if (++slot >= total) slot = 0;
  if (slot < n) {
    uint8_t i = lit[slot];
    uint8_t a = i / 6, c = i % 6;
    if (c >= a) c++;
    REG_WRITE(GPIO_OUT_W1TS_REG, 1UL << PINS[a]);
    REG_WRITE(GPIO_OUT_W1TC_REG, 1UL << PINS[c]);
    REG_WRITE(GPIO_ENABLE_W1TS_REG, (1UL << PINS[a]) | (1UL << PINS[c]));
  }
  portEXIT_CRITICAL_ISR(&mux);
}

// Segment bits: A=1 B=2 C=4 D=8 E=16 F=32 G=64
const uint8_t FONT[10] = {0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};

uint64_t bitOf(int code) { return 1ULL << code; }

void putDigit(uint64_t &on, int pos, int value) {
  for (int s = 0; s < 7; s++)
    if (FONT[value] & (1 << s)) on |= bitOf(1 + pos * 7 + s);
}

void render() {
  uint8_t next[42];
  uint8_t n = 0;

  if (mode == AUTO) {                             // self test, one LED at a time
    next[n++] = (millis() / 300) % 42;
  } else if (mode == SCAN) {
    next[n++] = scanStep;
  } else if (mode == ALL_ON) {
    for (int i = 0; i < 42; i++) next[n++] = i;
  } else {
    uint64_t on = 0;
    if (mode == CLOCK) {
      bool blink = (millis() / 500) % 2 == 0;
      if (timeOffset >= 0) {
        long t = (timeOffset + millis() / 1000) % 86400;
        int h = t / 3600, m = (t / 60) % 60;
        putDigit(on, 0, h / 10); putDigit(on, 1, h % 10);
        putDigit(on, 2, m / 10); putDigit(on, 3, m % 10);
        if (blink) on |= bitOf(29);
      } else {                                    // "--:--" until time is set
        for (int d = 0; d < 4; d++) on |= bitOf(1 + d * 7 + 6);
      }
    } else {
      int v = number;
      for (int d = 3; d >= 0; d--) {
        putDigit(on, d, v % 10);
        v /= 10;
        if (v == 0) break;
      }
    }
    for (int b = 0; b < 6; b++)
      if (icons & (1 << b)) on |= bitOf(31 + b);

    for (int i = 0; i < 42; i++)
      if (codes[i] && (on & bitOf(codes[i]))) next[n++] = i;
  }

  portENTER_CRITICAL(&mux);
  for (int i = 0; i < n; i++) lit[i] = next[i];
  litCount = n;
  portEXIT_CRITICAL(&mux);
}

int arg(const char *name) { return server.arg(name).toInt(); }
void ok() { render(); server.send(200, "text/plain", "ok"); }

void setup() {
  for (int i = 0; i < 7; i++) pinMode(PINS[i], OUTPUT);
  REG_WRITE(GPIO_ENABLE_W1TC_REG, ALL_MASK);

  prefs.begin("led7", false);
  if (prefs.getBytes("codes", codes, 42) != 42) memset(codes, 0, 42);

  bool taught = false;
  for (int i = 0; i < 42; i++) if (codes[i]) taught = true;
  if (!taught) mode = AUTO;             // not set up yet: run self test
  pinMode(8, OUTPUT);                   // blue LED on the board

  WiFi.mode(WIFI_AP);
  WiFi.softAP("LED7-Setup", "12345678");
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // helps many C3 Super Mini boards

  server.on("/", []() { server.send_P(200, "text/html", PAGE); });
  server.on("/codes", []() {
    String s = "[";
    for (int i = 0; i < 42; i++) { if (i) s += ','; s += codes[i]; }
    server.send(200, "application/json", s + "]");
  });
  server.on("/scan", []() {
    scanStep = constrain(arg("i"), 0, 41);
    mode = SCAN;
    ok();
  });
  server.on("/set", []() {
    int i = constrain(arg("i"), 0, 41);
    codes[i] = constrain(arg("e"), 0, 36);
    prefs.putBytes("codes", codes, 42);
    ok();
  });
  server.on("/time", []() {
    long now = arg("t");
    timeOffset = (now - (long)(millis() / 1000) + 86400) % 86400;
    ok();
  });
  server.on("/show", []() {
    mode = (Mode)constrain(arg("m"), 0, 2);
    if (server.hasArg("n")) number = constrain(arg("n"), 0, 9999);
    ok();
  });
  server.on("/icons", []() { icons = arg("v"); ok(); });
  server.begin();

  timer = timerBegin(1000000);          // 1 MHz
  timerAttachInterrupt(timer, &refresh);
  timerAlarm(timer, 150, true, 0);      // next LED every 150 us
}

void loop() {
  server.handleClient();
  digitalWrite(8, (millis() / 500) % 2);  // blinking = firmware is running
  static uint32_t last = 0;
  if (millis() - last > 100) { last = millis(); render(); }
  delay(2);
}
