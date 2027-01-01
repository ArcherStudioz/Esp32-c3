// OLED clock (SSD1306 128x64 I2C) for ESP32-C3 Super Mini. No internet needed.
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Wire.h>
#include <Preferences.h>
#include <BLEDevice.h>
#include <sys/time.h>
#include <time.h>
#include <esp_wifi.h>
#include <math.h>
#include <string.h>

enum Screen { BOOT, CLOCKFACE, EYES, CONNECT, PORTAL };
struct Bone { float x1, y1, x2, y2; };
struct ClockData {
  bool timeSet, old, hour12;     // old = restored after power off
  int hour, minute, second, ms, day, month, year;
  char phone[8];
};

#define SDA_PIN 5
#define SCL_PIN 6
#define OLED 0x3C

WebServer server(80);
DNSServer dns;
Preferences prefs;
bool timeSet = false, hour12 = true;
int bright = 200;
bool oldTime = false, wantPortal = false;
Screen screen = BOOT;
uint32_t since = 0;
char phone[8] = "----";
String bleCmd;
volatile bool bleReady = false;

//<ANIM>
// ===== bone animation: everything big is made of sticks that bend and join =====
static uint8_t fb[1024];
#define MAXB 64
static Bone tgt[MAXB], from[MAXB], cur[MAXB], dying[MAXB];
static int nt = 0, nc = 0, nd = 0;
static long lastKey = -1;
static uint32_t changedAt = 0;

static void px(int x, int y) {
  if (x >= 0 && x < 128 && y >= 0 && y < 64) fb[x + (y / 8) * 128] |= 1 << (y & 7);
}
static void dot(float cx, float cy, float r) {
  for (int x = (int)(cx - r); x <= (int)(cx + r + 1); x++)
    for (int y = (int)(cy - r); y <= (int)(cy + r + 1); y++)
      if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r + 0.3f) px(x, y);
}
// a stick from end to end, bent sideways by "bend" pixels, brush radius r
static void stick(const Bone &b, float bend, float r) {
  float dx = b.x2 - b.x1, dy = b.y2 - b.y1, len = sqrtf(dx * dx + dy * dy);
  float mx = (b.x1 + b.x2) / 2, my = (b.y1 + b.y2) / 2;
  if (len > 0.1f) { mx -= dy / len * bend * 2; my += dx / len * bend * 2; }
  int steps = (int)(len + fabsf(bend)) + 1;
  for (int i = 0; i <= steps; i++) {
    float t = (float)i / steps, u = 1 - t;
    dot(u * u * b.x1 + 2 * u * t * mx + t * t * b.x2, u * u * b.y1 + 2 * u * t * my + t * t * b.y2, r);
  }
}
// old LED font: pointed segment, used when a stick has landed
static void led(const Bone &b, float bend) {
  bool flat = fabsf(b.x2 - b.x1) >= fabsf(b.y2 - b.y1);
  int a0 = lroundf(flat ? fminf(b.x1, b.x2) : fminf(b.y1, b.y2));
  int a1 = lroundf(flat ? fmaxf(b.x1, b.x2) : fmaxf(b.y1, b.y2));
  int mid = lroundf(flat ? b.y1 : b.x1);
  for (int r = -2; r <= 2; r++) {
    int from0 = a0 + (flat ? 2 : 1) + abs(r), to = a1 - 1 - abs(r);
    for (int i = from0; i <= to; i++) {
      int off = lroundf(bend * sinf(3.14159f * (i - a0) / (float)(a1 - a0)));
      if (flat) px(i, mid + r + off); else px(mid + r + off, i);
    }
  }
}
static void block(int x, int y, int w, int h) {
  for (int i = x; i < x + w; i++) for (int j = y; j < y + h; j++) px(i, j);
}
// old 3x5 block font for small text, one octal digit per row
static const char CHARS[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-:.";
static const uint16_t GLYPH[] = {
  075557,026227,071747,071717,055711,074717,074757,071111,075757,075717,
  025755,065656,034443,065556,074647,074644,034553,055755,072227,011152,055655,
  044447,057755,065555,025552,065644,025563,065655,034216,072222,055557,055552,
  055775,055255,055222,071247,000700,002020,000002};
static void text(int y, const char *s, int size, int x = -1) {
  if (x < 0) x = (128 - ((int)strlen(s) * 4 - 1) * size) / 2;
  for (; *s; s++, x += 4 * size) {
    const char *p = strchr(CHARS, *s);
    if (!p) continue;
    uint16_t g = GLYPH[p - CHARS];
    for (int i = 0; i < 15; i++)
      if (g & (040000 >> i)) block(x + (i % 3) * size, y + (i / 3) * size, size, size);
  }
}
static void add(float x1, float y1, float x2, float y2) {
  if (nt < MAXB) tgt[nt++] = {x1, y1, x2, y2};
}

static const uint8_t FONT[10] = {0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};
static const char *SEG7[7] = {"0020","2022","2224","0424","0204","0002","0222"};

static const char *strokes(char c) {
  switch (c) {
    case 'A': return "0400002020240222";
    case 'B': return "00040010102121120212122323141404";
    case 'C': return "200000040424";
    case 'D': return "000400101021212323141404";
    case 'E': return "2000000404240212";
    case 'F': return "200000040212";
    case 'G': return "20000004042424222212";
    case 'H': return "000420240222";
    case 'I': return "002010140424";
    case 'K': return "000420020224";
    case 'L': return "00040424";
    case 'M': return "0400001212202024";
    case 'N': return "040000242420";
    case 'O': return "0020202424040400";
    case 'P': return "0400002020222202";
    case 'S': return "20000002022222242404";
    case 'T': return "00201014";
    case 'Y': return "001220121214";
    case '-': return "0222";
    case '.': return "1414";
    default:  return "";
  }
}

// one character on a 2x4 grid; big = bones, otherwise thin small text
static void glyph(char c, float x, float y, float sx, float sy, bool big) {
  auto put = [&](const char *s) {
    float a = x + (s[0] - '0') * sx, b = y + (s[1] - '0') * sy;
    float e = x + (s[2] - '0') * sx, f = y + (s[3] - '0') * sy;
    if (big) add(a, b, e, f);
    else { Bone t = {a, b, e, f}; stick(t, 0, 0.4f); }
  };
  if (c >= '0' && c <= '9') {
    for (int i = 0; i < 7; i++) if (FONT[c - '0'] & (1 << i)) put(SEG7[i]);
  } else {
    for (const char *s = strokes(c); *s; s += 4) put(s);
  }
}
static void word(const char *s, float y, float sx, float sy, float adv, bool big) {
  float x = (128 - ((strlen(s) - 1) * adv + 2 * sx)) / 2;
  for (; *s; s++, x += adv) glyph(*s, x, y, sx, sy, big);
}

static void eyeShape(float cx, float cy, float w, float h) {
  float a = w / 2, b = h / 2, c = a * 0.55f, e = b * 0.55f;
  float p[9][2] = {{-c,-b},{c,-b},{a,-e},{a,e},{c,b},{-c,b},{-a,e},{-a,-e},{-c,-b}};
  for (int i = 0; i < 8; i++) add(cx + p[i][0], cy + p[i][1], cx + p[i+1][0], cy + p[i+1][1]);
}
static float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static float ease(float v) { v = clamp01(v); return v * v * (3 - 2 * v); }

static void robotEyes(float t) {
  float look = -14 * ease((t - 1.2f) / 0.3f) + 28 * ease((t - 2.4f) / 0.4f) - 14 * ease((t - 3.6f) / 0.3f);
  float squeeze = ease((t - 4.3f) / 0.25f) - ease((t - 5.3f) / 0.25f);
  float pulse = (t > 5.8f && t < 7.4f) ? sinf((t - 5.8f) * 7.85f) : 0;
  float blink = (fabsf(t - 1.0f) < 0.12f || fabsf(t - 4.0f) < 0.12f || fabsf(t - 7.6f) < 0.12f) ? 0.15f : 1;
  for (int side = 0; side < 2; side++) {
    float dir = side ? -1 : 1;
    float s = (1 + dir * look / 70) * (1 + dir * 0.22f * pulse);
    float cx = (side ? 92 : 36) + look * 0.6f;
    eyeShape(cx, 32, 36 * s * (1 + 0.25f * squeeze), 40 * s * blink * (1 - 0.7f * squeeze));
    float ph = 7 * s * blink * (1 - 0.8f * squeeze);
    add(cx + look * 0.45f, 32 - ph / 2, cx + look * 0.45f, 32 + ph / 2);   // pupil
  }
}

static void bigClock(const ClockData &d) {
  int h = d.hour;
  if (d.hour12) { h %= 12; if (h == 0) h = 12; }
  int n[4] = {h / 10, h % 10, d.minute / 10, d.minute % 10};
  const int X[4] = {2, 30, 71, 99};
  for (int i = 0; i < 4; i++) {
    if (!d.timeSet) add(X[i] + 2, 36, X[i] + 21, 36);
    else if (!(i == 0 && d.hour12 && n[0] == 0)) glyph('0' + n[i], X[i] + 2, 17, 9.5f, 9.25f, true);
  }
  add(62.5f, 27.5f, 62.5f, 27.5f);
  add(62.5f, 42.5f, 62.5f, 42.5f);
}

static float dist(const Bone &a, const Bone &b) {
  float x = (a.x1 + a.x2 - b.x1 - b.x2) / 2, y = (a.y1 + a.y2 - b.y1 - b.y2) / 2;
  return x * x + y * y;
}
// when the picture changes, pick which old stick flies to which new place
static void regroup(uint32_t now) {
  bool used[MAXB] = {false}, done[MAXB] = {false};
  for (int j = 0; j < nt; j++)                       // sticks already in place stay
    for (int i = 0; i < nc; i++)
      if (!used[i] && dist(cur[i], tgt[j]) < 0.5f && fabsf(cur[i].x2 - cur[i].x1 - tgt[j].x2 + tgt[j].x1) < 1
          && fabsf(cur[i].y2 - cur[i].y1 - tgt[j].y2 + tgt[j].y1) < 1) {
        used[i] = done[j] = true; from[j] = cur[i]; break;
      }
  for (int j = 0; j < nt; j++) {                     // the rest take the nearest stick
    if (done[j]) continue;
    int best = -1, any = -1;
    for (int i = 0; i < nc; i++) {
      if (any < 0 || dist(cur[i], tgt[j]) < dist(cur[any], tgt[j])) any = i;
      if (!used[i] && (best < 0 || dist(cur[i], tgt[j]) < dist(cur[best], tgt[j]))) best = i;
    }
    if (best >= 0) { used[best] = true; from[j] = cur[best]; }
    else if (any >= 0) from[j] = {cur[any].x2, cur[any].y2, cur[any].x2, cur[any].y2};   // sprout from a joint
    else from[j] = {64, 32, 64, 32};
  }
  nd = 0;
  for (int i = 0; i < nc; i++) if (!used[i]) dying[nd++] = cur[i];
  changedAt = now;
}

// ms = time since this screen started
static void render(Screen sc, uint32_t ms, uint32_t now, const ClockData &d) {
  memset(fb, 0, sizeof(fb));
  nt = 0;
  float t = ms / 1000.0f, knob = 2.3f, thick = 1.1f;
  long key = sc * 100000L;

  if (sc == BOOT) {
    if (t < 0.9f) {                                     // loose bones spinning
      key += 1;
      for (int i = 0; i < 24; i++) {
        float a = i * 2.4f + t * 3, r = 12 + (i * 7) % 20 + 10 * t;
        float x = 64 + cosf(a) * r * 1.7f, y = 32 + sinf(a) * r * 0.8f;
        add(x, y, x + cosf(a * 3) * 8, y + sinf(a * 3) * 8);
      }
    } else { key += 2; word("CLOCK", 16, 7, 8, 24, true); }
  } else if (sc == CLOCKFACE) {
    if (d.timeSet) key += d.hour * 100 + d.minute + 1;
    bigClock(d);
    knob = 2.8f; thick = 1.4f;
  } else if (sc == EYES) {
    robotEyes(t);
    thick = 1.6f; knob = 2.4f;
  } else if (sc == CONNECT) {
    if (t < 2.2f) { key += 1; word("HELLO", 14, 6, 7, 22, true); }
    else { key += 2; word("OPEN", 5, 6, 5, 21, true); word("PAGE", 36, 6, 5, 21, true); }
  } else if (sc == PORTAL) {
    if (t < 1.0f) {                                     // all sticks join into one bone
      key += 1;
      for (int i = 0; i < 12; i++) add(16 + i * 8, 32, 24 + i * 8, 32);
    } else { key += 2; word("SET", 5, 7, 5, 24, true); word("TIME", 36, 6, 5, 22, true); }
  }

  bool changed = key != lastKey;
  if (changed) { regroup(now); lastKey = key; }

  uint32_t age = now - changedAt;
  nc = nt;
  for (int j = 0; j < nt; j++) {
    float p = clamp01(((float)age - (j % 16) * 22) / 550.0f);   // one after another
    float q = p - 1, e = 1 + 2.4f * q * q * q + 1.4f * q * q;    // overshoot, then snap
    Bone &a = from[j], &b = tgt[j];
    cur[j] = {a.x1 + (b.x1 - a.x1) * e, a.y1 + (b.y1 - a.y1) * e, a.x2 + (b.x2 - a.x2) * e, a.y2 + (b.y2 - a.y2) * e};
    float bend = sinf(p * 3.14159f) * ((j & 1) ? 6 : -6);
    if (sc == CLOCKFACE && p >= 1 && d.timeSet && d.ms < 400)    // tick: sticks twang
      bend = sinf(d.ms / 400.0f * 9.42f) * 1.8f * (1 - d.ms / 400.0f) * ((j & 1) ? 1 : -1);
    bool colon = sc == CLOCKFACE && j >= nt - 2;
    bool landed = p >= 1 && sc != EYES;
    if (colon && landed) {
      if (d.ms < 500 || !d.timeSet) block(60, (int)cur[j].y1 - 2, 6, 6);
    } else if (landed && sc == CLOCKFACE) {
      led(cur[j], bend);                                 // LED font digits
    } else {
      stick(cur[j], bend, landed ? 1.5f : thick);
      if (!landed) { dot(cur[j].x1, cur[j].y1, knob); dot(cur[j].x2, cur[j].y2, knob); }
    }
  }
  if (age < 350) {                                       // leftover sticks shrink away
    float s = 1 - age / 350.0f;
    for (int i = 0; i < nd; i++) {
      float mx = (dying[i].x1 + dying[i].x2) / 2, my = (dying[i].y1 + dying[i].y2) / 2;
      Bone b = {mx + (dying[i].x1 - mx) * s, my + (dying[i].y1 - my) * s, mx + (dying[i].x2 - mx) * s, my + (dying[i].y2 - my) * s};
      stick(b, 5 * (1 - s), 0.8f);
    }
  }

  // small thin text (not part of the bones)
  if (sc == CLOCKFACE && d.timeSet && age > 500) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d-%02d-%04d", d.month, d.day, d.year);
    text(0, buf, 2, 0);
    if (d.hour12) text(0, d.hour < 12 ? "AM" : "PM", 2, 113);
    if (d.old) text(58, "CHECK TIME", 1);
    else block(2, 61, (d.second * 124) / 59, 2);
  }
  if (sc == BOOT && t > 1.6f) text(52, "HELLO", 2);
  if (sc == CONNECT && t < 2.2f) {
    char buf[20];
    snprintf(buf, sizeof(buf), "PHONE %s", d.phone);
    text(52, buf, 2);
  }
}
//</ANIM>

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

void go(Screen s) { screen = s; since = millis(); }

void saveTime() { if (timeSet) prefs.putLong64("t", (int64_t)time(nullptr)); }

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
  oldTime = false;
  wantPortal = false;
  saveTime();
  if (screen == PORTAL || screen == CONNECT) go(CLOCKFACE);
  return true;
}

void setOption(char key, int v) {
  if (key == 'H') { hour12 = (v != 24); prefs.putBool("h12", hour12); }
  if (key == 'B') { bright = constrain(v, 1, 255); prefs.putInt("b", bright); cmd(0x81); cmd(bright); }
}

const char PAGE[] = R"HTML(<!doctype html><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<style>
body{font-family:sans-serif;background:#0b0f1a;color:#eee;text-align:center;overflow-x:hidden}
.c{background:#182036;border-radius:18px;margin:12px;padding:12px;animation:pop .7s both}
.c:nth-of-type(2){animation-delay:.15s}.c:nth-of-type(3){animation-delay:.3s}
@keyframes pop{0%{transform:scale(.2) skewX(25deg);opacity:0}60%{transform:scale(1.06) skewX(-6deg);opacity:1}100%{transform:none}}
h2{animation:bend 2s infinite}@keyframes bend{50%{transform:skewX(-10deg) scaleY(.85)}}
input,select,button{font-size:18px;margin:6px;padding:10px;border-radius:10px;border:0;max-width:90%}
button{background:#3b82f6;color:#fff}button:active{transform:scale(.9)}
</style>
<h2>MY CLOCK</h2>
<div class="c"><input id="t" type="datetime-local" step="1"><br>
<button onclick="send('t='+t.value)">Set this time</button>
<button onclick="sync()">Use phone time</button><p id="m"></p></div>
<div class="c"><select onchange="send('h='+this.value)"><option value="">Hour format</option>
<option value="12">12 hour AM/PM</option><option value="24">24 hour</option></select></div>
<div class="c">Brightness<br><input type="range" min="1" max="255" onchange="send('b='+this.value)"></div>
<script>
const t=document.getElementById('t'),m=document.getElementById('m');
function send(q){clearTimeout(auto);fetch('/set?'+q).then(r=>r.text()).then(x=>m.textContent=x)}
function phone(){const n=new Date();n.setMinutes(n.getMinutes()-n.getTimezoneOffset());return n.toISOString().slice(0,19)}
function sync(){t.value=phone();send('t='+t.value)}
t.value=phone();
m.textContent='Phone time will be used in 8 seconds. Tap the time box to change it.';
const auto=setTimeout(sync,8000);
t.onfocus=t.oninput=()=>{clearTimeout(auto);m.textContent='Choose your time, then tap Set this time.'};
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
  oledBegin();
  cmd(0x81); cmd(bright);
  int64_t saved = prefs.getLong64("t", 0);      // restore time after power off
  if (saved > 0) {
    struct timeval tv = {(time_t)saved, 0};
    settimeofday(&tv, nullptr);
    timeSet = oldTime = true;
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP("My-Clock", "12345678");
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  dns.start(53, "*", WiFi.softAPIP());            // makes the page pop up

  server.on("/", []() {
    if (screen != PORTAL) wantPortal = true;
    server.send(200, "text/html", PAGE);
  });
  server.on("/set", []() {
    bool good = true;
    if (server.hasArg("t")) good = setClock(server.arg("t"));
    if (server.hasArg("h")) setOption('H', server.arg("h").toInt());
    if (server.hasArg("b")) setOption('B', server.arg("b").toInt());
    server.send(200, "text/plain", good ? "Saved" : "Wrong date or time");
  });
  server.onNotFound([]() {
    server.sendHeader("Location", "http://192.168.4.1/");
    server.send(302, "text/plain", "");
  });
  server.begin();
  bleBegin();
  go(BOOT);
}

void loop() {
  dns.processNextRequest();
  server.handleClient();

  if (bleReady) {               // Bluetooth: T=2027-01-01 17:39  H=12  B=200
    if (bleCmd.length() > 2 && bleCmd[1] == '=') {
      char k = toupper(bleCmd[0]);
      if (k == 'T') setClock(bleCmd.substring(2));
      else setOption(k, bleCmd.substring(2).toInt());
    }
    bleReady = false;
  }

  uint32_t ms = millis();
  static int phones = 0;
  int n = WiFi.softAPgetStationNum();
  if (n > phones) {                                 // someone connected
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) == ESP_OK && list.num > 0) {
      uint8_t *mac = list.sta[list.num - 1].mac;
      snprintf(phone, sizeof(phone), "%02X%02X", mac[4], mac[5]);
    }
    go(CONNECT);
  }
  if (n == 0 && phones > 0) { saveTime(); wantPortal = false; go(CLOCKFACE); }
  phones = n;

  uint32_t age = millis() - since;
  if (wantPortal && screen != BOOT && (screen != CONNECT || age > 2000)) { wantPortal = false; go(PORTAL); }
  else if (screen == BOOT && age > 3000) go(CLOCKFACE);
  else if (screen == CLOCKFACE && age > 10000) go(EYES);     // idle: clock 10 s, then eyes
  else if (screen == EYES && age > 8000) go(CLOCKFACE);
  else if (screen == CONNECT && age > 6000) go(CLOCKFACE);
  else if (screen == PORTAL && age > 30000) go(CLOCKFACE);

  static uint32_t lastSave = 0;
  if (ms - lastSave >= 60000) { lastSave = ms; saveTime(); }

  static uint32_t last = 0;
  if (millis() - last >= 40) {
    last = millis();
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    time_t sec = tv.tv_sec;
    struct tm t;
    localtime_r(&sec, &t);
    ClockData d = {timeSet, oldTime, hour12, t.tm_hour, t.tm_min, t.tm_sec, (int)(tv.tv_usec / 1000),
                   t.tm_mday, t.tm_mon + 1, t.tm_year + 1900, ""};
    strcpy(d.phone, phone);
    render(screen, millis() - since, millis(), d);
    show();
  }
  delay(2);
}
