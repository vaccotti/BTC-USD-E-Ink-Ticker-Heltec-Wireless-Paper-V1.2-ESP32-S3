/*
  BTC/USD ticker for Heltec Wireless Paper V1.2.

  Each wake: Wi-Fi, NTP, price, full e-ink refresh, then deep sleep for
  2 minutes (same cadence as the old delay(120000)). The panel keeps the
  image without power. Last price and the clock base live in RTC memory,
  so a failed fetch still shows the previous value and when it was taken.
*/

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_sleep.h>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include <sys/time.h>
#include <time.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <ArduinoJson.h>
#include "heltec-eink-modules.h"
#include "certs.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

// RTC microseconds since power-on. Keeps running through deep sleep.
extern "C" uint64_t esp_clk_rtc_time(void);

EInkDisplay_WirelessPaperV1_2 display;

// UTC-3, no daylight-saving. configTime() applies the same offset.
static const long GMT_OFFSET_SEC = -3L * 3600L;
static const int DST_OFFSET_SEC = 0;
static const uint32_t SLEEP_SECONDS = 120;
static const time_t TIME_VALID_AFTER = 1700000000; // ~2023-11-14
static const uint32_t RTC_MAGIC = 0xB7C071CCu;

static const char* BINANCE_URL =
    "https://data-api.binance.vision/api/v3/ticker/24hr?symbol=BTCUSDT";
static const char* COINBASE_URL =
    "https://api.exchange.coinbase.com/products/BTC-USD/stats";
static const char* COINGECKO_URL =
    "https://api.coingecko.com/api/v3/simple/price?ids=bitcoin&vs_currencies=usd&include_24hr_change=true";

static const char* SRC_BINANCE = "Binance BTCUSDT";
static const char* SRC_COINBASE = "Coinbase BTC-USD";
static const char* SRC_GECKO = "CoinGecko USD";

struct RtcState {
  uint32_t magic;
  float price;
  float pct;
  uint8_t hasPrice;
  uint8_t hasPct;
  uint8_t hasClock;
  char fetchHm[8];
  char source[24];
  time_t ntpEpoch;
  uint64_t ntpRtcUs;
};

RTC_DATA_ATTR RtcState rtcState;

static volatile bool gTimeSynced = false;

extern "C" void tickerTimeSyncCb(struct timeval* /*tv*/) {
  gTimeSynced = true;
}

static bool timeIsValid() {
  return time(nullptr) > TIME_VALID_AFTER;
}

static void ensureRtc() {
  if (rtcState.magic == RTC_MAGIC) return;
  memset(&rtcState, 0, sizeof(rtcState));
  rtcState.magic = RTC_MAGIC;
}

// Same TZ string the ESP32 core builds for configTime(-3h, 0).
static void applyTimezone() {
  setenv("TZ", "UTC3DST3", 1);
  tzset();
}

static void rememberClock() {
  if (!timeIsValid()) return;
  rtcState.ntpEpoch = time(nullptr);
  rtcState.ntpRtcUs = esp_clk_rtc_time();
  rtcState.hasClock = 1;
  rtcState.magic = RTC_MAGIC;
}

static bool restoreClock() {
  if (!rtcState.hasClock || rtcState.ntpEpoch <= TIME_VALID_AFTER) return false;
  uint64_t nowUs = esp_clk_rtc_time();
  if (nowUs < rtcState.ntpRtcUs) return false;
  uint64_t deltaUs = nowUs - rtcState.ntpRtcUs;
  if (deltaUs > 14ULL * 24ULL * 3600ULL * 1000000ULL) return false;

  struct timeval tv;
  tv.tv_sec = rtcState.ntpEpoch + (time_t)(deltaUs / 1000000ULL);
  tv.tv_usec = (suseconds_t)(deltaUs % 1000000ULL);
  settimeofday(&tv, nullptr);
  return timeIsValid();
}

static bool connectWifi() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.disconnect(true);
  delay(100);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
  }
  bool ok = WiFi.status() == WL_CONNECTED;
  Serial.print(ok ? "Wi-Fi ok " : "Wi-Fi fallo");
  if (ok) Serial.print(WiFi.localIP());
  Serial.println();
  return ok;
}

static bool syncTime(uint32_t timeoutMs) {
  gTimeSynced = false;
  sntp_set_time_sync_notification_cb(tickerTimeSyncCb);
  configTime(GMT_OFFSET_SEC, DST_OFFSET_SEC, "pool.ntp.org", "time.nist.gov");

  unsigned long t0 = millis();
  while (millis() - t0 < timeoutMs) {
    if (gTimeSynced && timeIsValid()) return true;
    delay(200);
  }
  return false;
}

static void formatHmDate(char* hm, size_t hmN, char* date, size_t dateN) {
  strncpy(hm, "--:--", hmN);
  hm[hmN - 1] = '\0';
  strncpy(date, "--/--/----", dateN);
  date[dateN - 1] = '\0';
  if (!timeIsValid()) return;

  struct tm t;
  time_t now = time(nullptr);
  localtime_r(&now, &t);
  strftime(hm, hmN, "%H:%M", &t);
  strftime(date, dateN, "%d/%m/%Y", &t);
}

static bool httpsGet(const char* url, String& body, int& code, bool insecure) {
  WiFiClientSecure client;
  if (insecure) client.setInsecure();
  else client.setCACert(ROOT_CAS);
  client.setTimeout(12);

  HTTPClient http;
  http.setTimeout(12000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, url)) {
    code = -1;
    return false;
  }
  http.addHeader("User-Agent", "btc-eink-ticker");
  http.addHeader("Accept", "application/json");

  code = http.GET();
  if (code != HTTP_CODE_OK) {
    http.end();
    return false;
  }
  body = http.getString();
  http.end();
  return body.length() > 0;
}

// Verified TLS first. One insecure retry only when the socket never came up
// (CA rotation, clock skew). An HTTP error is not retried.
static bool httpsGetPreferVerified(const char* url, String& body, int& code, bool& insecureUsed) {
  insecureUsed = false;
  if (httpsGet(url, body, code, false)) return true;
  if (code > 0) return false;
  if (httpsGet(url, body, code, true)) {
    insecureUsed = true;
    return true;
  }
  return false;
}

static bool parseBinance(const String& body, float& price, float& pct) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonVariant lp = doc["lastPrice"];
  JsonVariant cp = doc["priceChangePercent"];
  if (lp.isNull() || cp.isNull()) return false;
  price = lp.as<float>();
  pct = cp.as<float>();
  return price > 0.f;
}

static bool parseCoinbase(const String& body, float& price, float& pct) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonVariant last = doc["last"];
  JsonVariant open = doc["open"];
  if (last.isNull() || open.isNull()) return false;
  float lastPx = last.as<float>();
  float openPx = open.as<float>();
  if (lastPx <= 0.f || openPx <= 0.f) return false;
  price = lastPx;
  pct = (lastPx - openPx) / openPx * 100.f;
  return true;
}

static bool parseGecko(const String& body, float& price, float& pct) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonVariant usd = doc["bitcoin"]["usd"];
  JsonVariant chg = doc["bitcoin"]["usd_24h_change"];
  if (usd.isNull() || chg.isNull()) return false;
  price = usd.as<float>();
  pct = chg.as<float>();
  return price > 0.f;
}

struct Quote {
  float price;
  float pct;
  bool ok;
  bool insecure;
  int code;
  const char* source;
};

static bool fetchQuote(Quote& q) {
  q.ok = false;
  q.insecure = false;
  q.code = 0;
  q.source = "";
  q.price = 0;
  q.pct = 0;

  String body;
  bool insecure = false;
  int code = 0;
  int httpSeen = 0;
  bool sawBadJson = false;

  if (httpsGetPreferVerified(BINANCE_URL, body, code, insecure)) {
    if (parseBinance(body, q.price, q.pct)) {
      q.ok = true;
      q.insecure = insecure;
      q.code = code;
      q.source = SRC_BINANCE;
      return true;
    }
    sawBadJson = true;
  } else if (code > 0) {
    httpSeen = code;
  }

  body = "";
  if (httpsGetPreferVerified(COINBASE_URL, body, code, insecure)) {
    if (parseCoinbase(body, q.price, q.pct)) {
      q.ok = true;
      q.insecure = insecure;
      q.code = code;
      q.source = SRC_COINBASE;
      return true;
    }
    sawBadJson = true;
  } else if (code > 0) {
    httpSeen = code;
  }

  body = "";
  if (httpsGetPreferVerified(COINGECKO_URL, body, code, insecure)) {
    if (parseGecko(body, q.price, q.pct)) {
      q.ok = true;
      q.insecure = insecure;
      q.code = code;
      q.source = SRC_GECKO;
      return true;
    }
    sawBadJson = true;
  } else if (code > 0) {
    httpSeen = code;
  }

  if (httpSeen > 0) q.code = httpSeen;
  else if (sawBadJson) q.code = -3;
  else q.code = code;
  return false;
}

static void formatPrice(float price, char* out, size_t n) {
  if (!(price > 0.f) || isnan(price) || n < 4) {
    strncpy(out, "$--", n);
    out[n - 1] = '\0';
    return;
  }
  uint32_t v = (uint32_t)lroundf(price);
  if (v == 0) {
    strncpy(out, "$0", n);
    out[n - 1] = '\0';
    return;
  }

  char rev[20];
  int ni = 0;
  int digits = 0;
  while (v > 0 && ni < (int)sizeof(rev)) {
    if (digits > 0 && digits % 3 == 0) rev[ni++] = ',';
    rev[ni++] = (char)('0' + (v % 10));
    v /= 10;
    digits++;
  }

  size_t o = 0;
  if (o + 1 < n) out[o++] = '$';
  while (ni > 0 && o + 1 < n) out[o++] = rev[--ni];
  out[o] = '\0';
}

static void formatPct(float pct, bool hasPct, char* out, size_t n) {
  if (!hasPct || isnan(pct)) {
    strncpy(out, "--.--%", n);
    out[n - 1] = '\0';
    return;
  }
  float shown = pct;
  if (fabsf(shown) < 0.005f) shown = 0.f;
  if (shown > 999.99f) shown = 999.99f;
  if (shown < -999.99f) shown = -999.99f;
  // num is shorter than `out` so "+%s%%" cannot truncate on any dtostrf result.
  char num[16];
  dtostrf(shown, 0, 2, num);
  char* p = num;
  while (*p == ' ') p++;
  if (shown >= 0.f) snprintf(out, n, "+%s%%", p);
  else snprintf(out, n, "%s%%", p);
}

static void makeStatus(char* out, size_t n, bool wifiOk, bool fresh, int code,
                       const char* source, bool insecure, const char* fetchHm) {
  if (fresh && source && source[0]) {
    if (insecure) snprintf(out, n, "%s (TLS)", source);
    else snprintf(out, n, "%s", source);
    return;
  }

  char err[20];
  if (!wifiOk) {
    strncpy(err, "sin Wi-Fi", sizeof(err));
    err[sizeof(err) - 1] = '\0';
  } else if (code == -3) {
    strncpy(err, "JSON", sizeof(err));
    err[sizeof(err) - 1] = '\0';
  } else if (code > 0) {
    snprintf(err, sizeof(err), "HTTP %d", code);
  } else {
    strncpy(err, "sin respuesta", sizeof(err));
    err[sizeof(err) - 1] = '\0';
  }

  if (fetchHm && fetchHm[0] && strcmp(fetchHm, "--:--") != 0) {
    snprintf(out, n, "%s - dato de %s", err, fetchHm);
  } else {
    snprintf(out, n, "%s", err);
  }
}

static int textW(const char* s) {
  return (int)display.getTextWidth(s);
}

static int baselineY(const char* s, int top, int height) {
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  return top + (height - (int)h) / 2 - y1;
}

static void drawChevron(int cx, int cy, bool up) {
  const int w = 14;
  const int h = 8;
  const int thick = 2;
  for (int t = 0; t < thick; t++) {
    int o = t;
    if (up) {
      display.drawLine(cx - w / 2, cy + h / 2 - o, cx, cy - h / 2 - o, BLACK);
      display.drawLine(cx, cy - h / 2 - o, cx + w / 2, cy + h / 2 - o, BLACK);
    } else {
      display.drawLine(cx - w / 2, cy - h / 2 + o, cx, cy + h / 2 + o, BLACK);
      display.drawLine(cx, cy + h / 2 + o, cx + w / 2, cy - h / 2 + o, BLACK);
    }
  }
}

static void drawDashboard(const char* hm, const char* date, const char* price,
                          const char* pct, bool hasPct, bool pctUp, const char* status) {
  display.clearMemory();
  display.setRotation(1);
  display.setTextWrap(false);

  const int W = display.width();
  const int H = display.height();
  display.fillRect(0, 0, W, H, WHITE);

  const int SAFE_L = 26;
  const int SAFE_R = 18;
  const int HEADER_H = 30;
  const int FOOTER_H = 24;
  const int STATUS_H = 10;

  display.fillRect(0, 0, W, HEADER_H, BLACK);
  display.setTextColor(WHITE);
  display.setTextSize(2);
  display.setCursor(SAFE_L, baselineY("BTC/USD", 0, HEADER_H));
  display.print("BTC/USD");

  display.setTextSize(1);
  display.setCursor(W - SAFE_R - textW(hm), 6);
  display.print(hm);
  display.setCursor(W - SAFE_R - textW(date), 18);
  display.print(date);

  display.fillRect(0, H - FOOTER_H, W, FOOTER_H, BLACK);
  display.setTextSize(1);
  display.setCursor((W - textW("Don't trust, verify")) / 2,
                    baselineY("Don't trust, verify", H - FOOTER_H, FOOTER_H));
  display.print("Don't trust, verify");

  const int statusTop = H - FOOTER_H - STATUS_H;
  int centerTop = HEADER_H + 2;
  int centerH = statusTop - 2 - centerTop;
  if (centerH < 8) centerH = 8;

  // Leave the percent and a small gap to the right of a 6-digit price
  // ("$100,000") on the 250px landscape panel. Size 4 is 24px/glyph;
  // size 3 is 18px. The loop picks the largest size that fits.
  display.setTextSize(1);
  int pctWidth = textW(pct);
  const int gap = 8;
  const int rightPad = 6;
  int maxPriceW = W - SAFE_L - pctWidth - gap - rightPad;
  if (maxPriceW < 48) maxPriceW = W - SAFE_L - SAFE_R;

  int priceSize = 2;
  for (int s = 4; s >= 2; s--) {
    display.setTextSize(s);
    priceSize = s;
    if ((int)display.getTextWidth(price) <= maxPriceW) break;
  }

  display.setTextColor(BLACK);
  display.setTextSize(priceSize);
  int priceH = (int)display.getTextHeight(price);
  int priceY = baselineY(price, centerTop, centerH);
  display.setCursor(SAFE_L, priceY);
  display.print(price);

  display.setTextSize(1);
  int pctX = W - rightPad - pctWidth;
  int pctY = priceY + (priceH > 8 ? priceH - 8 : 0);
  if (pctY + 8 > statusTop - 1) pctY = statusTop - 9;
  display.setCursor(pctX, pctY);
  display.print(pct);
  if (hasPct) drawChevron(pctX + pctWidth / 2, pctY - 10, pctUp);

  display.setTextSize(1);
  display.setTextColor(BLACK);
  int sw = textW(status);
  int sx = (W - sw) / 2;
  if (sx < 2) sx = 2;
  display.setCursor(sx, statusTop + 1);
  display.print(status);

  display.update();
}

static void radioOff() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  esp_wifi_stop();
  btStop();
}

static void sleepNow() {
  Serial.flush();
  radioOff();
  Platform::prepareToSleep();
  esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_SECONDS * 1000000ULL);
  esp_deep_sleep_start();
}

void runCycle() {
  Serial.begin(115200);
  delay(50);
  ensureRtc();
  applyTimezone();

  bool hadClock = restoreClock();
  bool wifi = connectWifi();
  bool ntp = false;
  if (wifi) ntp = syncTime(hadClock ? 4000 : 10000);
  if (ntp) rememberClock();

  char hm[8];
  char date[16];
  formatHmDate(hm, sizeof(hm), date, sizeof(date));

  Quote q = {};
  q.source = "";
  bool fresh = false;
  if (wifi) fresh = fetchQuote(q);

  if (fresh) {
    rtcState.price = q.price;
    rtcState.pct = q.pct;
    rtcState.hasPrice = 1;
    rtcState.hasPct = 1;
    rtcState.magic = RTC_MAGIC;
    strncpy(rtcState.source, q.source, sizeof(rtcState.source) - 1);
    rtcState.source[sizeof(rtcState.source) - 1] = '\0';
    if (timeIsValid()) {
      strncpy(rtcState.fetchHm, hm, sizeof(rtcState.fetchHm) - 1);
      rtcState.fetchHm[sizeof(rtcState.fetchHm) - 1] = '\0';
    }
    Serial.print(q.source);
    Serial.print(q.insecure ? " (TLS) " : " ");
  } else {
    Serial.print(wifi ? "precio fallo " : "sin Wi-Fi ");
    Serial.println(q.code);
  }

  char price[20];
  char pct[24];
  if (rtcState.hasPrice) formatPrice(rtcState.price, price, sizeof(price));
  else {
    strncpy(price, "$--", sizeof(price));
    price[sizeof(price) - 1] = '\0';
  }
  formatPct(rtcState.hasPrice ? rtcState.pct : 0.f, rtcState.hasPrice && rtcState.hasPct, pct, sizeof(pct));

  char status[48];
  makeStatus(status, sizeof(status), wifi, fresh, fresh ? 0 : q.code,
             fresh ? q.source : rtcState.source, fresh && q.insecure,
             rtcState.fetchHm);

  if (fresh) {
    Serial.print(price);
    Serial.print(' ');
    Serial.println(pct);
  } else {
    Serial.println(status);
  }

  bool pctUp = rtcState.hasPct && rtcState.pct >= 0.f;
  drawDashboard(hm, date, price, pct, rtcState.hasPrice && rtcState.hasPct, pctUp, status);

  rememberClock();
  sleepNow();
}
