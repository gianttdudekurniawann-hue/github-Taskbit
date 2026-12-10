#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <Wire.h>
#include <Preferences.h>
#include <RTClib.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include <FluxGarage_RoboEyes.h>

const char* WIFI_SSID = "wifi";
const char* WIFI_PASS = "pass";
const char* OTA_PASS  = "pass"; 
#define PIN_SDA 4
#define PIN_SCL 5
#define PIN_BTN 3 
#define PIN_BUZ 7
#define PIN_LED 6
const uint32_t REPEAT_S = 900;
const uint64_t CHECK_US = 60ULL * 1000000ULL;
const uint32_t LONG_PRESS_MS = 1500;

struct Task { uint32_t due; char course[24]; char title[40]; };
Task T[20]; int nT = 0; uint32_t winS = 86400;
RTC_DATA_ATTR uint32_t lastAlert = 0;

Adafruit_SH1106G display(128, 64, &Wire, -1);
RoboEyes<Adafruit_SH1106G> roboEyes(display);
RTC_DS3231 rtc;
Preferences pf;
WebServer server(80);
bool dispOk = false, netUp = false, sleepReq = false, testReq = false;

void buzInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_BUZ, 2000, 8);
#else
  ledcSetup(0, 2000, 8); ledcAttachPin(PIN_BUZ, 0);
#endif
}
void tone_(int f) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWriteTone(PIN_BUZ, f);
#else
  ledcWriteTone(0, f);
#endif
}
bool btn() { return digitalRead(PIN_BTN) == LOW; }

void initDisp() {
  if (dispOk) return;
  display.begin(0x3C, true);
  roboEyes.begin(128, 64, 100);
  roboEyes.setAutoblinker(ON, 3, 2);
  roboEyes.setIdleMode(ON, 2, 2);
  roboEyes.setCuriosity(ON);
  dispOk = true;
}

void sortTasks() {
  for (int i = 1; i < nT; i++) { Task k = T[i]; int j = i - 1; while (j >= 0 && T[j].due > k.due) { T[j + 1] = T[j]; j--; } T[j + 1] = k; }
}
void parseTasks(const String& s) {
  nT = 0; winS = 86400; int p = 0;
  while (p < (int)s.length() && nT < 20) {
    int e = s.indexOf('\n', p); if (e < 0) e = s.length();
    String l = s.substring(p, e); l.trim(); p = e + 1;
    if (l.startsWith("#win=")) { winS = l.substring(5).toInt(); continue; }
    int a = l.indexOf('|'), b = l.indexOf('|', a + 1);
    if (a < 0 || b < 0) continue;
    Task& t = T[nT++];
    t.due = (uint32_t)l.substring(0, a).toInt();
    strlcpy(t.course, l.substring(a + 1, b).c_str(), sizeof(t.course));
    strlcpy(t.title, l.substring(b + 1).c_str(), sizeof(t.title));
  }
  sortTasks();
}
void loadTasks() { pf.begin("taskbit", true); parseTasks(pf.getString("t", "")); pf.end(); }
void storeTasks(const String& s) { pf.begin("taskbit", false); pf.putString("t", s); pf.end(); }
int nearCount(uint32_t now) {
  int c = 0; for (int i = 0; i < nT; i++) if ((int32_t)(T[i].due - now) <= (int32_t)winS) c++; return c;
}
String dueLabel(uint32_t due, uint32_t now) {
  if ((int32_t)(due - now) < 0) return "TERLAMBAT";
  const char* H[] = {"MIN", "SEN", "SEL", "RAB", "KAM", "JUM", "SAB"};
  DateTime d(due); char b[40];
  snprintf(b, sizeof(b), "DEADLINE %s %02d:%02d", H[d.dayOfTheWeek()], d.hour(), d.minute());
  return String(b);
}

bool scrollText(const String& s) {
  display.setTextSize(2); display.setTextColor(SH110X_WHITE); display.setTextWrap(false);
  int w = s.length() * 12;
  for (int x = 128; x > -w; x -= 3) {
    display.clearDisplay(); display.setCursor(x, 24); display.print(s); display.display();
    if (btn()) { delay(200); return false; }
    delay(18);
  }
  return true;
}
void beepOnce(int f, int ms) { tone_(f); delay(ms); tone_(0); }

void runAlert(uint32_t now) {
  initDisp();
  lastAlert = now;
  int idx[20], n = 0;
  for (int i = 0; i < nT; i++) if ((int32_t)(T[i].due - now) <= (int32_t)winS) idx[n++] = i;
  if (!n) return;
  int32_t left = (int32_t)(T[idx[0]].due - now);
  // emosi sesuai urgensi
  if (left < 0)                { roboEyes.setMood(ANGRY); roboEyes.anim_confused(); }
  else if (left <= 3 * 3600)   { roboEyes.setMood(ANGRY); }
  else if (left <= 12 * 3600)  { roboEyes.setMood(TIRED); }
  else                         { roboEyes.setMood(HAPPY); roboEyes.anim_laugh(); }
  bool ack = false; uint32_t t0 = millis();
  while (millis() - t0 < 3500) { 
    roboEyes.update();
    bool on = ((millis() - t0) / 250) % 2 == 0;
    tone_(on ? (left <= 3 * 3600 ? 2800 : 2000) : 0);
    digitalWrite(PIN_LED, on);
    if (btn()) { ack = true; break; }
  }
  tone_(0); digitalWrite(PIN_LED, LOW);
  for (int k = 0; k < n && k < 5 && !ack; k++) {  
    Task& t = T[idx[k]];
    String s = String("TUGAS ") + t.course + " > " + t.title + " > " + dueLabel(t.due, now) + "      ";
    if (!scrollText(s)) ack = true;
  }
  roboEyes.setMood(DEFAULT);
}

void goSleep() {
  digitalWrite(PIN_LED, LOW); tone_(0);
  while (btn()) delay(10);
  if (dispOk) { display.clearDisplay(); display.display(); display.oled_command(SH110X_DISPLAYOFF); }
  WiFi.disconnect(true); WiFi.mode(WIFI_OFF);

  gpio_pullup_en((gpio_num_t)PIN_BTN);
  gpio_pulldown_dis((gpio_num_t)PIN_BTN);
  gpio_hold_en((gpio_num_t)PIN_BTN); 
  gpio_deep_sleep_hold_en();
  esp_deep_sleep_enable_gpio_wakeup(1ULL << PIN_BTN, ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_sleep_enable_timer_wakeup(CHECK_US);  
  esp_deep_sleep_start();
}
void doSleep() {
  roboEyes.setMood(TIRED);
  for (int i = 0; i < 30; i++) { roboEyes.update(); delay(40); }
  beepOnce(800, 120);
  goSleep();
}

void cors() { server.sendHeader("Access-Control-Allow-Origin", "*"); }
void setupServer() {
  server.on("/status", HTTP_GET, [] {
    cors(); char b[64];
    snprintf(b, sizeof(b), "{\"t\":%lu,\"n\":%d}", (unsigned long)rtc.now().unixtime(), nT);
    server.send(200, "application/json", b);
  });
  server.on("/tasks", HTTP_POST, [] {
    cors(); uint32_t now = rtc.now().unixtime();
    int before = nearCount(now);
    String body = server.arg("plain");
    parseTasks(body); storeTasks(body);
    if (nearCount(now) > before) lastAlert = 0; 
    roboEyes.anim_laugh(); beepOnce(1800, 80); 
    server.send(200, "text/plain", "ok");
  });
  server.on("/time", HTTP_POST, [] {
    cors(); rtc.adjust(DateTime((uint32_t)server.arg("plain").toInt()));
    server.send(200, "text/plain", "ok");
  });
  server.on("/ack", HTTP_POST, [] { cors(); lastAlert = rtc.now().unixtime(); server.send(200, "text/plain", "ok"); });
  server.on("/sleep", HTTP_POST, [] { cors(); sleepReq = true; server.send(200, "text/plain", "ok"); });
  server.on("/test", HTTP_POST, [] { cors(); testReq = true; server.send(200, "text/plain", "ok"); });
  server.onNotFound([] {
    cors();
    server.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
    server.sendHeader("Access-Control-Allow-Headers", "*");
    server.send(server.method() == HTTP_OPTIONS ? 204 : 404, "text/plain", "");
  });
}

void setup() {
  gpio_deep_sleep_hold_dis();   
  gpio_hold_dis((gpio_num_t)PIN_BTN);
  Serial.begin(115200);
  pinMode(PIN_BTN, INPUT_PULLUP); pinMode(PIN_LED, OUTPUT);
  buzInit(); Wire.begin(PIN_SDA, PIN_SCL); rtc.begin();
  loadTasks();
  uint32_t now = rtc.now().unixtime();

  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {
    if (nearCount(now) && now - lastAlert >= REPEAT_S) runAlert(now);
    goSleep();
  }
  initDisp(); 
  while (btn()) delay(10);
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm); 
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  setupServer();
}

void loop() {
  if (!netUp && WiFi.status() == WL_CONNECTED) {
    ArduinoOTA.setHostname("taskbit");  
    ArduinoOTA.setPassword(OTA_PASS);
    ArduinoOTA.begin();  
    MDNS.addService("http", "tcp", 80);
    server.begin(); netUp = true;
    Serial.print("WiFi OK, IP: "); Serial.println(WiFi.localIP());
  }
  if (netUp) { ArduinoOTA.handle(); server.handleClient(); }
  roboEyes.update();

  static uint32_t pr = 0; static bool held = false;
  uint32_t ms = millis(); bool down = btn();
  if (down && !held) { held = true; pr = ms; }
  if (down && held && ms - pr > LONG_PRESS_MS) { held = false; doSleep(); }
  if (!down && held) {  
    held = false;
    uint32_t now = rtc.now().unixtime(); lastAlert = now;
    if (nT == 0) roboEyes.anim_laugh();
    else for (int k = 0; k < nT && k < 3; k++)
      if (!scrollText(String(T[k].course) + " > " + T[k].title + " > " + dueLabel(T[k].due, now) + "      ")) break;
  }

  static uint32_t lt = 0;
  if (ms - lt > 1000) {
    lt = ms; uint32_t now = rtc.now().unixtime();
    if (nearCount(now) && now - lastAlert >= REPEAT_S) runAlert(now);
  }
  if (testReq) {
    testReq = false; roboEyes.anim_laugh(); beepOnce(2000, 150); beepOnce(2800, 150);
    scrollText("TES TASKBIT > KEYCHAIN TERHUBUNG      ");
  }
  if (sleepReq) { sleepReq = false; doSleep(); }
}
