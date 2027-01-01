// OLED clock (SSD1306 128x64 I2C) for ESP32-C3 Super Mini. No internet needed.
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Wire.h>
#include <Preferences.h>
#include <BLEDevice.h>
#include <sys/time.h>
#include <time.h>

#define SDA_PIN 5
#define SCL_PIN 6
#define OLED 0x3C

uint8_t fb[1024];
WebServer server(80);
DNSServer dns;
Preferences prefs;
bool timeSet = false, hour12 = true;
int bright = 200, fadeMs = 250;
uint32_t segStart[4][7];
bool segOn[4][7];
String bleCmd;
volatile bool bleReady = false;

void cmd(uint8_t c) {
  Wire.beginTransmission(OLED);
  Wire.write(0x00);
  Wire.write(c);
  Wire.endTransmission();
}

void oledBegin() {
  const uint8_t init[] = {0xAE,0xD5,0x80,0xA8,0x3F,0xD3,0x00,0x40,0x8D,0x14,0x20,0x00,
                          0xA1,0xC8,0xDA,0x12,0x81,0xC8,0xD9,0xF1,0xDB,0x40,0xA4,0xA6,0xAF};
  for (uint8_t c : init) cmd(c);
}

void show() {
  cmd(0x21); cmd(0); cmd(127);
  cmd(0x22); cmd(0); cmd(7);
  for (int i = 0; i < 1024; i += 16) {
    Wire.beginTransmission(OLED);
    Wire.write(0x40);
    Wire.write(fb + i, 16);
    Wire.endTransmission();
  }
}

// level 0..16 = fade amount (dot pattern)
void pixel(int x, int y, int level) {
  static const uint8_t bayer[4][4] = {{0,8,2,10},{12,4,14,6},{3,11,1,9},{15,7,13,5}};
  if (x < 0 || x > 127 || y < 0 || y > 63) return;
  if (bayer[y & 3][x & 3] < level) fb[x + (y / 8) * 128] |= 1 << (y & 7);
}

void box(int x, int y, int w, int h, int level) {
  for (int i = x; i < x + w; i++)
    for (int j = y; j < y + h; j++) pixel(i, j, level);
}

// segment shape with pointed ends, like the LED display
void hSeg(int x, int y, int level) {
  for (int r = 0; r < 5; r++) { int c = abs(r - 2); box(x + c, y + r, 16 - 2 * c, 1, level); }
}
void vSeg(int x, int y, int level) {
  for (int r = 0; r < 5; r++) { int c = abs(r - 2); box(x + r, y + c, 1, 19 - 2 * c, level); }
}

void segment(int x, int y, int s, int level) {
  switch (s) {
    case 0: hSeg(x + 4,  y,      level); break;  // A
    case 1: vSeg(x + 19, y + 3,  level); break;  // B
    case 2: vSeg(x + 19, y + 24, level); break;  // C
    case 3: hSeg(x + 4,  y + 41, level); break;  // D
    case 4: vSeg(x,      y + 24, level); break;  // E
    case 5: vSeg(x,      y + 3,  level); break;  // F
    case 6: hSeg(x + 4,  y + 21, level); break;  // G
  }
}

// tiny 3x5 font, drawn 2x
const char CHARS[] = "0123456789-APM";
const uint16_t GLYPH[] = {0x7B6F,0x2C97,0x73E7,0x73CF,0x5BC9,0x79CF,0x79EF,0x7249,
                          0x7BEF,0x7BCF,0x01C0,0x2BED,0x7BE4,0x5FED};

void text(int x, int y, const char *s) {
  for (; *s; s++, x += 8) {
    const char *p = strchr(CHARS, *s);
    if (!p) continue;
    uint16_t g = GLYPH[p - CHARS];
    for (int i = 0; i < 15; i++)
      if (g & (0x4000 >> i)) box(x + (i % 3) * 2, y + (i / 3) * 2, 2, 2, 16);
  }
}

const uint8_t FONT[10] = {0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};

void draw() {
  memset(fb, 0, sizeof(fb));
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);

  int h = t.tm_hour;
  if (hour12) { h %= 12; if (h == 0) h = 12; }
  int d[4] = {h / 10, h % 10, t.tm_min / 10, t.tm_min % 10};
  const int X[4] = {2, 30, 71, 99};
  uint32_t ms = millis();

  for (int i = 0; i < 4; i++) {
    uint8_t mask = timeSet ? FONT[d[i]] : 0x40;           // "--:--" before setup
    if (timeSet && hour12 && i == 0 && d[0] == 0) mask = 0;
    int order = 0;
    for (int s = 0; s < 7; s++) {
      bool on = mask & (1 << s);
      if (on != segOn[i][s]) {                            // lines change one by one
        segOn[i][s] = on;
        segStart[i][s] = ms + (order++) * (fadeMs / 2);
      }
      long e = (long)(ms - segStart[i][s]);
      int level = e <= 0 ? 0 : (e >= fadeMs ? 16 : e * 16 / fadeMs);
      if (!on) level = 16 - level;                        // fade out
      segment(X[i], 17, s, level);
    }
  }
  if (!timeSet || ms % 1000 < 500) { box(60, 29, 6, 6, 16); box(60, 45, 6, 6, 16); }

  if (timeSet) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%02d-%02d-%04d", t.tm_mon + 1, t.tm_mday, t.tm_year + 1900);
    text(0, 0, buf);
    if (hour12) text(112, 0, t.tm_hour < 12 ? "AM" : "PM");
  }
}

// "2027-01-01 17:39:00" (also accepts T between date and time)
bool setClock(String s) {
  s.replace('T', ' ');
  int y, mo, d, h, mi, sec = 0;
  if (sscanf(s.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &sec) < 5) return false;
  if (y < 2020 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59) return false;
  struct tm t = {};
  t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d;
  t.tm_hour = h; t.tm_min = mi; t.tm_sec = sec;
  struct timeval tv = {mktime(&t), 0};
  settimeofday(&tv, nullptr);
  timeSet = true;
  return true;
}

void setOption(char key, int v) {
  if (key == 'H') { hour12 = (v != 24); prefs.putBool("h12", hour12); }
  if (key == 'B') { bright = constrain(v, 1, 255); prefs.putInt("b", bright); cmd(0x81); cmd(bright); }
  if (key == 'F') { fadeMs = constrain(v, 50, 1000); prefs.putInt("f", fadeMs); }
}

const char PAGE[] = R"HTML(<!doctype html><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<style>body{font-family:sans-serif;background:#111;color:#eee;text-align:center}
input,select,button{font-size:18px;margin:6px;padding:10px;border-radius:8px}</style>
<h2>My Clock</h2>
<input id="t" type="datetime-local" step="1"><br>
<button onclick="send('t='+t.value)">Set date and time</button><br>
<button onclick="sync()">Use phone time</button><br>
<select onchange="send('h='+this.value)"><option value="">Hour format</option>
<option value="12">12 hour AM/PM</option><option value="24">24 hour</option></select><br>
Brightness<br><input type="range" min="1" max="255" onchange="send('b='+this.value)"><br>
Fade speed (left = fast)<br><input type="range" min="50" max="1000" onchange="send('f='+this.value)">
<p id="m"></p>
<script>
const t=document.getElementById('t');
function send(q){fetch('/set?'+q).then(r=>r.text()).then(x=>document.getElementById('m').textContent=x)}
function sync(){const n=new Date();n.setMinutes(n.getMinutes()-n.getTimezoneOffset());
t.value=n.toISOString().slice(0,19);send('t='+t.value)}
</script>)HTML";

class BleWrite : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) override {
    if (bleReady) return;
    bleCmd = c->getValue().c_str();
    bleCmd.trim();
    bleReady = true;
  }
};
class BleLink : public BLEServerCallbacks {
  void onDisconnect(BLEServer *s) override { s->startAdvertising(); }
};

void bleBegin() {
  BLEDevice::init("ClockC3");
  BLEServer *s = BLEDevice::createServer();
  s->setCallbacks(new BleLink());
  BLEService *svc = s->createService("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
  BLECharacteristic *rx = svc->createCharacteristic("6E400002-B5A3-F393-E0A9-E50E24DCCA9E",
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new BleWrite());
  svc->start();
  BLEDevice::getAdvertising()->addServiceUUID(svc->getUUID());
  BLEDevice::startAdvertising();
}

void setup() {
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  prefs.begin("clock", false);
  hour12 = prefs.getBool("h12", true);
  bright = prefs.getInt("b", 200);
  fadeMs = prefs.getInt("f", 250);
  oledBegin();
  cmd(0x81); cmd(bright);

  WiFi.mode(WIFI_AP);
  WiFi.softAP("My-Clock", "12345678");
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  dns.start(53, "*", WiFi.softAPIP());            // makes the page pop up

  server.on("/", []() { server.send(200, "text/html", PAGE); });
  server.on("/set", []() {
    bool good = true;
    if (server.hasArg("t")) good = setClock(server.arg("t"));
    if (server.hasArg("h")) setOption('H', server.arg("h").toInt());
    if (server.hasArg("b")) setOption('B', server.arg("b").toInt());
    if (server.hasArg("f")) setOption('F', server.arg("f").toInt());
    server.send(200, "text/plain", good ? "Saved" : "Wrong date or time");
  });
  server.onNotFound([]() {
    server.sendHeader("Location", "http://192.168.4.1/");
    server.send(302, "text/plain", "");
  });
  server.begin();
  bleBegin();
}

void loop() {
  dns.processNextRequest();
  server.handleClient();

  if (bleReady) {               // Bluetooth: T=2027-01-01 17:39  H=12  B=200  F=250
    if (bleCmd.length() > 2 && bleCmd[1] == '=') {
      char k = toupper(bleCmd[0]);
      if (k == 'T') setClock(bleCmd.substring(2));
      else setOption(k, bleCmd.substring(2).toInt());
    }
    bleReady = false;
  }

  static uint32_t last = 0;
  if (millis() - last >= 40) { last = millis(); draw(); show(); }
  delay(2);
}
