/*
  C3 SMART CLOCK - ESP32-C3 Super Mini + SSD1306 128x64
  Timezone: Philippines (UTC+8), 12-hour AM/PM.
  Wi-Fi is used for initial/current NTP synchronization. Once synced,
  millis() keeps time while offline until reboot or clock drift accumulates.

  Wiring:
    OLED VCC -> 3V3       OLED GND -> G
    OLED SCL -> GPIO4     OLED SDA -> GPIO3
    Battery divider midpoint -> GPIO2 (ADC)
    Button -> between GPIO0 and GPIO1

  Button implementation:
    GPIO0 is driven LOW; GPIO1 is INPUT_PULLUP. Pressing the button
    connects GPIO1 to GPIO0/LOW. Do not hold this button while resetting
    or powering on: GPIO0 is a boot-strapping pin.

  Battery divider recommended for a single-cell Li-ion battery:
    Battery + -- 100k --+-- GPIO2
                       |
                      100k
                       |
    Battery - ----------+-- GND
    This halves the battery voltage. Calibrate BATTERY_CALIBRATION if needed.
    Never connect a battery directly to GPIO2. Do not connect USB 5V to ADC.
*/

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <time.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#define OLED_SDA       3
#define OLED_SCL       4
#define BUTTON_SENSE   1
#define BUTTON_DRIVE   0
#define BATTERY_PIN    2

#define SCREEN_WIDTH   128
#define SCREEN_HEIGHT  64
#define OLED_RESET     -1
#define OLED_ADDRESS   0x3C

// 100k/100k divider: ADC pin voltage x 2 = battery voltage.
// Adjust this calibration against a multimeter if required.
static constexpr float DIVIDER_RATIO = 2.0f;
static constexpr float BATTERY_CALIBRATION = 1.00f;
static constexpr float BATTERY_EMPTY = 3.30f;
static constexpr float BATTERY_FULL  = 4.20f;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

bool displayAwake = true;
bool clockValid = false;
bool wifiConfigured = false;
uint32_t lastInteraction = 0;
uint32_t lastClockDraw = 0;
uint32_t lastBatteryRead = 0;
uint32_t lastButtonCheck = 0;
uint32_t lastFade = 0;
int batteryPercent = -1;
int currentContrast = 0;
int targetContrast = 220;
bool previousPressed = false;
bool animating = false;
uint32_t animationStart = 0;

void setContrast(uint8_t value) {
  // SSD1306 contrast command.
  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(value);
}

float readBatteryVoltage() {
  // ESP32-C3 ADC is configured for 12-bit readings.
  // Averaging reduces display jitter; ADC calibration may vary by board.
  uint32_t sum = 0;
  for (int i = 0; i < 12; ++i) {
    sum += analogReadMilliVolts(BATTERY_PIN);
    delay(2);
  }
  float pinVolts = (sum / 12.0f) / 1000.0f;
  return pinVolts * DIVIDER_RATIO * BATTERY_CALIBRATION;
}

void updateBattery() {
  float volts = readBatteryVoltage();
  int pct = (int)lroundf((volts - BATTERY_EMPTY) * 100.0f /
                         (BATTERY_FULL - BATTERY_EMPTY));
  batteryPercent = constrain(pct, 0, 100);
}

void drawBattery(int x, int y, int pct) {
  display.drawRect(x, y, 19, 9, SSD1306_WHITE);
  display.fillRect(x + 19, y + 2, 2, 5, SSD1306_WHITE);
  int fillWidth = map(constrain(pct, 0, 100), 0, 100, 0, 15);
  if (fillWidth > 0) display.fillRect(x + 2, y + 2, fillWidth, 5, SSD1306_WHITE);
}

void drawClock() {
  struct tm timeinfo;
  bool valid = getLocalTime(&timeinfo, 10);
  if (valid) clockValid = true;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextWrap(false);

  if (!valid && !clockValid) {
    display.setTextSize(1);
    display.setCursor(12, 17);
    display.print("C3 SMART CLOCK");
    display.setCursor(13, 34);
    display.print("Waiting for time...");
    display.setCursor(23, 50);
    display.print("Connect Wi-Fi");
    display.display();
    return;
  }

  if (!valid) {
    // getLocalTime can briefly fail; keep a friendly status rather than
    // presenting an invented date/time.
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.print("TIME SYNC INTERRUPTED");
    display.setCursor(0, 20);
    display.print("Reconnect Wi-Fi");
    display.display();
    return;
  }

  char timeText[12];
  char dateText[24];
  char dayText[16];
  strftime(timeText, sizeof(timeText), "%I:%M:%S", &timeinfo);
  if (timeText[0] == '0') memmove(timeText, timeText + 1, strlen(timeText));
  strftime(dateText, sizeof(dateText), "%B %d, %Y", &timeinfo);
  strftime(dayText, sizeof(dayText), "%A", &timeinfo);

  // Small top status row.
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("PHILIPPINES  UTC+8");
  if (batteryPercent >= 0) {
    drawBattery(104, 0, batteryPercent);
  }

  // Main time. The vertical offset gently oscillates to create a subtle
  // bending/bobbing transition without distorting glyphs.
  uint32_t phase = millis() % 1800;
  float wave = sinf((phase / 1800.0f) * 2.0f * PI);
  int bend = (int)lroundf(wave * 2.0f);
  display.setTextSize(2);
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(timeText, 0, 0, &x1, &y1, &tw, &th);
  display.setCursor((SCREEN_WIDTH - (int)tw) / 2, 19 + bend);
  display.print(timeText);

  display.setTextSize(1);
  display.setCursor(48, 42);
  display.print(timeinfo.tm_hour >= 12 ? "PM" : "AM");

  display.setCursor(0, 55);
  display.print(dayText);
  display.setCursor(75, 55);
  display.print(dateText);
  display.display();
}

void beginOpenAnimation() {
  displayAwake = true;
  animating = true;
  animationStart = millis();
  currentContrast = 0;
  targetContrast = 220;
  display.ssd1306_command(SSD1306_DISPLAYON);
  setContrast(0);
  lastInteraction = millis();
}

void beginCloseAnimation() {
  if (!displayAwake) return;
  animating = true;
  animationStart = millis();
  targetContrast = 0;
}

void updateAnimation() {
  if (!animating || millis() - lastFade < 12) return;
  lastFade = millis();

  const uint32_t duration = 420;
  float t = constrain((millis() - animationStart) / (float)duration, 0.0f, 1.0f);
  if (targetContrast == 220) {
    // Ease-out fade-in.
    float eased = 1.0f - (1.0f - t) * (1.0f - t);
    currentContrast = (int)(220.0f * eased);
    setContrast(currentContrast);
    if (t >= 1.0f) animating = false;
  } else {
    // Ease-in fade-out.
    float eased = t * t;
    currentContrast = (int)(220.0f * (1.0f - eased));
    setContrast(currentContrast);
    if (t >= 1.0f) {
      display.ssd1306_command(SSD1306_DISPLAYOFF);
      displayAwake = false;
      animating = false;
    }
  }
}

void handleButton() {
  // GPIO0 is the low-side output; GPIO1 has the pull-up.
  bool pressed = (digitalRead(BUTTON_SENSE) == LOW);
  if (pressed && !previousPressed) {
    lastInteraction = millis();
    if (!displayAwake) beginOpenAnimation();
    else if (animating && targetContrast == 0) beginOpenAnimation();
    else {
      // Brief press while awake refreshes the screen and resets idle timer.
      drawClock();
    }
  }
  previousPressed = pressed;
}

void setup() {
  Serial.begin(115200);
  delay(150);

  pinMode(BUTTON_DRIVE, OUTPUT);
  digitalWrite(BUTTON_DRIVE, LOW);
  pinMode(BUTTON_SENSE, INPUT_PULLUP);

  analogReadResolution(12);
  analogSetPinAttenuation(BATTERY_PIN, ADC_11db);

  Wire.begin(OLED_SDA, OLED_SCL);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("SSD1306 not found. Check wiring/address.");
    while (true) delay(1000);
  }

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(19, 24);
  display.print("C3 SMART CLOCK");
  display.display();
  delay(350);

  updateBattery();

  // Philippines Standard Time, UTC+8 (no daylight saving).
  configTime(8 * 3600, 0, "pool.ntp.org", "time.google.com", "time.nist.gov");

  WiFi.mode(WIFI_STA);
  WiFiManager wm;
  wm.setConfigPortalTimeout(180);
  wm.setConnectTimeout(20);
  wifiConfigured = wm.autoConnect("C3-SMART-CLOCK-SETUP");

  if (wifiConfigured) {
    Serial.print("Wi-Fi connected: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("Wi-Fi setup timed out; clock will show time after sync.");
  }

  lastInteraction = millis();
  currentContrast = 220;
  setContrast(220);
  drawClock();
}

void loop() {
  handleButton();
  updateAnimation();

  if (millis() - lastBatteryRead >= 30000) {
    lastBatteryRead = millis();
    updateBattery();
  }

  if (displayAwake && millis() - lastClockDraw >= 250) {
    lastClockDraw = millis();
    drawClock();
  }

  if (displayAwake && !animating &&
      millis() - lastInteraction >= 10000) {
    beginCloseAnimation();
  }

  delay(2);
}
