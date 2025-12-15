/*
  BTC/USD E-Ink Ticker for Heltec Wireless Paper V1.2 (ESP32-S3)

  - Fetches BTC price and 24h percentage change from Binance public API
  - Displays price, percentage and trend arrow on an e-ink screen
  - Uses NTP for local date & time
  - Refreshes every 2 minutes

  Hardware:
  - Heltec Wireless Paper V1.2 (ESP32-S3)

  This project is fully open-source.
*/

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <math.h>
#include "heltec-eink-modules.h"

EInkDisplay_WirelessPaperV1_2 display;

/* ===================== USER CONFIG ===================== */

// WiFi credentials (REPLACE WITH YOUR OWN)
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";

// Binance public API endpoint
const char* BINANCE_URL =
  "https://data-api.binance.vision/api/v3/ticker/24hr?symbol=BTCUSDT";

// Timezone (UTC-3 example)
static const long GMT_OFFSET_SEC = -3L * 3600L;
static const int  DST_OFFSET_SEC = 0;

/* ====================================================== */

// Cached data
float  lastPrice = NAN;
float  lastPct   = NAN;
String lastTime  = "--:--";
String lastDate  = "--/--/----";
int    lastNetCode = 0;

/* ---------- Minimal JSON string extraction ---------- */
bool extractField(const String& json, const char* key, String& out) {
  String p = "\""; p += key; p += "\":\"";
  int i = json.indexOf(p);
  if (i < 0) return false;
  int s = i + p.length();
  int e = json.indexOf("\"", s);
  if (e < 0) return false;
  out = json.substring(s, e);
  return true;
}

/* ---------- Fetch BTC price and 24h change ---------- */
bool fetchBTC(float& price, float& pct, int& codeOut) {
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(15000);

  HTTPClient http;
  http.setTimeout(15000);

  if (!http.begin(client, BINANCE_URL)) {
    codeOut = -1;
    return false;
  }

  int code = http.GET();
  codeOut = code;

  if (code != 200) {
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();

  String p, c;
  if (!extractField(payload, "lastPrice", p)) return false;
  if (!extractField(payload, "priceChangePercent", c)) return false;

  price = p.toFloat();
  pct   = c.toFloat();
  return true;
}

/* ---------- Ensure WiFi connection ---------- */
void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;

  WiFi.disconnect(true);
  delay(200);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
  }
}

/* ---------- NTP time sync ---------- */
bool syncTimeOnce(uint32_t timeoutMs = 15000) {
  configTime(GMT_OFFSET_SEC, DST_OFFSET_SEC, "pool.ntp.org", "time.nist.gov");

  unsigned long t0 = millis();
  while (millis() - t0 < timeoutMs) {
    if (time(nullptr) > 1700000000) return true;
    delay(200);
  }
  return false;
}

/* ---------- Get local date & time ---------- */
bool getLocalDateTime(String& hhmmOut, String& ddmmyyyyOut) {
  time_t now = time(nullptr);
  if (now < 1700000000) return false;

  struct tm t;
  localtime_r(&now, &t);

  char b1[8];
  char b2[16];
  strftime(b1, sizeof(b1), "%H:%M", &t);
  strftime(b2, sizeof(b2), "%d/%m/%Y", &t);

  hhmmOut = b1;
  ddmmyyyyOut = b2;
  return true;
}

/* ---------- UI helpers ---------- */
int textW(const String& s) {
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  return (int)w;
}

int baselineCenteredY(const String& s, int top, int height) {
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  return top + (height - (int)h) / 2 - y1;
}

/* ---------- Chevron trend indicator ---------- */
void drawChevronBadge(int cx, int cy, bool up) {
  const int w = 14;
  const int h = 8;
  const int thick = 2;

  for (int t = 0; t < thick; t++) {
    int o = t;
    if (up) {
      display.drawLine(cx - w/2, cy + h/2 - o, cx, cy - h/2 - o, BLACK);
      display.drawLine(cx,       cy - h/2 - o, cx + w/2, cy + h/2 - o, BLACK);
    } else {
      display.drawLine(cx - w/2, cy - h/2 + o, cx, cy + h/2 + o, BLACK);
      display.drawLine(cx,       cy + h/2 + o, cx + w/2, cy - h/2 + o, BLACK);
    }
  }
}

/* ---------- Main dashboard drawing ---------- */
void drawDashboard() {
  display.clearMemory();
  display.setRotation(1);

  const int W = display.width();
  const int H = display.height();

  display.fillRect(0, 0, W, H, WHITE);

  const int SAFE_L = 26;
  const int SAFE_R = 18;
  const int HEADER_H = 30;
  const int FOOTER_H = 24;

  // Header
  display.fillRect(0, 0, W, HEADER_H, BLACK);
  display.setTextColor(WHITE);
  display.setTextSize(2);
  display.setCursor(SAFE_L, baselineCenteredY("BTC/USD", 0, HEADER_H));
  display.print("BTC/USD");

  display.setTextSize(1);
  display.setCursor(W - SAFE_R - textW(lastTime), 6);
  display.print(lastTime);
  display.setCursor(W - SAFE_R - textW(lastDate), 18);
  display.print(lastDate);

  // Footer
  display.fillRect(0, H - FOOTER_H, W, FOOTER_H, BLACK);
  display.setCursor((W - textW("Don't trust, verify")) / 2,
                    baselineCenteredY("Don't trust, verify", H - FOOTER_H, FOOTER_H));
  display.print("Don't trust, verify");

  // Center content
  int centerTop = HEADER_H + 6;
  int centerBottom = H - FOOTER_H - 6;
  int availH = centerBottom - centerTop;

  String priceStr = isnan(lastPrice) ? "$--" : ("$" + String((long)lastPrice));
  String pctStr   = isnan(lastPct) ? "--.--%" :
                    ((lastPct >= 0 ? "+" : "") + String(lastPct, 2) + "%");

  display.setTextColor(BLACK);
  display.setTextSize(4);

  int16_t px1, py1; uint16_t pw, ph;
  display.getTextBounds(priceStr, 0, 0, &px1, &py1, &pw, &ph);

  int priceY = centerTop + (availH - ph) / 2 - py1;
  display.setCursor(SAFE_L, priceY);
  display.print(priceStr);

  display.setTextSize(1);
  int pctX = W - SAFE_R - textW(pctStr);
  int pctY = priceY + 20;
  display.setCursor(pctX, pctY);
  display.print(pctStr);

  if (!isnan(lastPct)) {
    drawChevronBadge(pctX + textW(pctStr) / 2, pctY - 10, lastPct >= 0);
  }

  display.update();
}

/* ---------- Setup ---------- */
void setup() {
  Serial.begin(115200);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  ensureWiFi();
  syncTimeOnce();

  float p, c;
  int code;
  if (fetchBTC(p, c, code)) {
    lastPrice = p;
    lastPct = c;
  }

  getLocalDateTime(lastTime, lastDate);
  drawDashboard();
}

/* ---------- Loop ---------- */
void loop() {
  delay(120000); // Refresh every 2 minutes

  ensureWiFi();

  float p, c;
  int code;
  if (fetchBTC(p, c, code)) {
    lastPrice = p;
    lastPct = c;
    getLocalDateTime(lastTime, lastDate);
  }

  drawDashboard();
}
