/*
  WooCommerce Order Announcer - ESP32 + MAX98357A + 0.91" OLED + Google TTS
  -------------------------------------------------------------------------
  Checks your WooCommerce store every few seconds using the REST API.
  On every NEW order it:
    - shows the order on the 0.91" OLED
    - speaks "New order received of amount 1499 rupees" (English or Hindi)
      using free Google Translate text-to-speech (no account, no API key)
    - lights the onboard LED while speaking

  No plugin or code needed on the website - only WooCommerce API keys.
  No SD card, no voice files to upload.

  WIRING (DOIT ESP32 DevKit V1)
    OLED 0.91"   VCC->3V3   GND->GND   SCL->D22   SDA->D21
    MAX98357A    VIN->VIN(5V)  GND->GND  BCLK->D26  LRC->D25  DIN->D27
    Speaker -> MAX98357A + and -      (SD and GAIN pins: leave unconnected)

  LIBRARIES (Arduino Library Manager)
    - ArduinoJson (v7)      by Benoit Blanchon
    - Adafruit SSD1306      by Adafruit (also installs Adafruit GFX)
    - ESP8266Audio          by Earle F. Philhower (v2.x, works on ESP32 core 3.x)
*/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "AudioFileSourcePROGMEM.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutputI2S.h"

// ================== YOUR SETTINGS ==================
const char* WIFI_SSID        = "YOUR_WIFI_NAME";
const char* WIFI_PASSWORD    = "YOUR_WIFI_PASSWORD";

const char* STORE_URL        = "https://yourstore.com";   // no "/" at the end
const char* CONSUMER_KEY     = "ck_xxxxxxxxxxxxxxxxxxxxxxxx";
const char* CONSUMER_SECRET  = "cs_xxxxxxxxxxxxxxxxxxxxxxxx";

// Send keys in the URL instead of an Authorization header.
// Set to true only if you get HTTP 401 with correct keys (some hosts strip the header).
const bool  KEYS_IN_URL      = false;

// Which order statuses to announce:
//   processing = COD + paid online orders
//   on-hold    = bank transfer (BACS) / cheque orders
//   completed  = orders WooCommerce auto-completes (virtual + downloadable products only)
const char* ORDER_STATUSES   = "processing";

const char* VOICE_LANGUAGE   = "hi";    // "en" = English, "hi" = Hindi

const unsigned long CHECK_INTERVAL_MS = 10000;  // 10 s (shared hosting: 15000-30000)
const float VOLUME = 1.0;                       // 0.1 (quiet) to 1.5 (loud) - higher may distort
const bool  TEST_SPEAKER_ON_BOOT = true;        // says a sample order at startup
// ===================================================

// What the speaker says
String makeMessage(long amount) {
  if (String(VOICE_LANGUAGE) == "hi") {
    return String(amount) + " रुपये का नया ऑर्डर आया है";
  }
  return "New order received of amount " + String(amount) + " rupees";
}

// ---------- Pins ----------
#define I2S_BCLK  26
#define I2S_LRC   25
#define I2S_DOUT  27
#define LED_PIN    2      // onboard blue LED

// ---------- Objects ----------
Adafruit_SSD1306 display(128, 32, &Wire, -1);
AudioOutputI2S* audioOut;
WiFiClientSecure client;
HTTPClient http;

// Voice (MP3 from Google) is downloaded into this RAM buffer, then played
const size_t VOICE_BUF_SIZE = 48 * 1024;
uint8_t* voiceBuf = nullptr;
size_t   voiceLen = 0;

// ---------- Order tracking ----------
const int MAX_SEEN = 100;
long seenIds[MAX_SEEN];
int  seenIndex = 0;
bool firstCheck = true;
unsigned long lastCheckTime = 0;

String idleLine1 = "Waiting for orders";
String idleLine2 = "READY";
bool errorOnScreen = false;

// ===================================================
//  DISPLAY
// ===================================================
// line1: small text (max 21 chars), line2: big text (max 10 chars)
void showScreen(String line1, String line2) {
  if (line1.length() > 21) line1 = line1.substring(0, 21);
  if (line2.length() > 10) line2 = line2.substring(0, 10);

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(line1);
  display.setTextSize(2);
  display.setCursor(0, 14);
  display.print(line2);
  display.display();
}

// ===================================================
//  VOICE (Google Translate TTS -> MP3 -> MAX98357A)
// ===================================================
String urlEncode(const String& s) {
  String out;
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

// Downloads the spoken sentence as an MP3 into voiceBuf
bool downloadVoice(const String& text) {
  String url = "https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob&tl=" +
               String(VOICE_LANGUAGE) + "&q=" + urlEncode(text);

  HTTPClient tts;
  tts.useHTTP10(true);                 // simple, non-chunked reply
  tts.setUserAgent("Mozilla/5.0");
  tts.setTimeout(8000);
  tts.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!tts.begin(client, url)) return false;

  const char* wantedHeaders[] = {"Content-Type"};
  tts.collectHeaders(wantedHeaders, 1);

  int code = tts.GET();
  if (code != 200) {
    Serial.printf("Google TTS error: HTTP %d\n", code);
    tts.end();
    return false;
  }

  // Google sometimes answers with an HTML page (captcha / block) instead of MP3
  String type = tts.header("Content-Type");
  if (type.indexOf("audio") < 0) {
    Serial.println("Google TTS did not send audio (got: " + type + ")");
    tts.end();
    return false;
  }

  Stream* stream = tts.getStreamPtr();
  voiceLen = 0;
  unsigned long start = millis();
  while ((tts.connected() || stream->available()) &&
         voiceLen < VOICE_BUF_SIZE && millis() - start < 8000) {
    int n = stream->available();
    if (n > 0) {
      n = min((size_t)n, VOICE_BUF_SIZE - voiceLen);
      voiceLen += stream->readBytes(voiceBuf + voiceLen, n);
    } else {
      delay(2);
    }
  }
  tts.end();
  return voiceLen > 0;
}

bool playVoice() {
  AudioFileSourcePROGMEM source(voiceBuf, voiceLen);
  AudioGeneratorMP3 mp3;
  if (!mp3.begin(&source, audioOut)) {
    Serial.println("Could not decode the voice MP3");
    return false;
  }
  while (mp3.isRunning()) {
    if (!mp3.loop()) mp3.stop();
  }
  return true;
}

// Short beep - used if Google TTS is not reachable
void beep() {
  audioOut->SetRate(16000);               // samples are always 16-bit
  audioOut->SetChannels(1);
  audioOut->begin();
  int16_t sample[2];
  for (int i = 0; i < 16000 / 3; i++) {          // ~0.33 s, 400 Hz
    int16_t v = ((i / 20) % 2) ? 6000 : -6000;
    sample[0] = sample[1] = v;
    while (!audioOut->ConsumeSample(sample)) {}
  }
  audioOut->stop();
}

void speakOrder(long amount) {
  digitalWrite(LED_PIN, HIGH);
  String text = makeMessage(amount);
  Serial.println("Speaking: " + text);
  if (!voiceBuf || !downloadVoice(text) || !playVoice()) {
    Serial.println("Could not get voice from Google - beeping instead");
    beep(); delay(150); beep();
  }
  digitalWrite(LED_PIN, LOW);
}

// ===================================================
//  ORDERS
// ===================================================
bool isSeen(long id) {
  for (int i = 0; i < MAX_SEEN; i++) {
    if (seenIds[i] == id) return true;
  }
  return false;
}

void markSeen(long id) {
  seenIds[seenIndex] = id;
  seenIndex = (seenIndex + 1) % MAX_SEEN;
}

// The OLED font is ASCII-only: drop other characters (e.g. Hindi names)
String asciiOnly(const char* s) {
  String out;
  for (; *s; s++) {
    if ((uint8_t)*s >= 32 && (uint8_t)*s < 127) out += *s;
  }
  return out;
}

void announceOrder(JsonObject order) {
  const char* number    = order["number"] | "?";
  const char* total     = order["total"] | "0";
  const char* firstName = order["billing"]["first_name"] | "";
  const char* lastName  = order["billing"]["last_name"] | "";

  long amount = lround(atof(total));   // 1499.50 -> 1500

  Serial.printf("\nNEW ORDER #%s | Rs. %s | %s %s\n", number, total, firstName, lastName);

  idleLine1 = "#" + String(number) + " " + asciiOnly(firstName);
  idleLine2 = "Rs." + String(amount);
  showScreen(idleLine1, idleLine2);

  speakOrder(amount);
}

void showError(String msg) {
  showScreen(msg, "ERROR");
  errorOnScreen = true;
}

void checkOrders() {
  // Only real orders (see ORDER_STATUSES) - no abandoned carts / pending payments
  String url = String(STORE_URL) +
               "/wp-json/wc/v3/orders?status=" + ORDER_STATUSES +
               "&orderby=id&order=desc" +
               (firstCheck
                  ? String("&per_page=100&_fields=id")
                  : String("&per_page=20&_fields=id,number,total,billing.first_name,billing.last_name"));
  if (KEYS_IN_URL) {
    url += String("&consumer_key=") + CONSUMER_KEY +
           "&consumer_secret=" + CONSUMER_SECRET;
  }

  unsigned long t0 = millis();

  int code = -1;
  for (int attempt = 1; attempt <= 2; attempt++) {
    if (!http.begin(client, url)) {
      Serial.println("\nCould not start the request");
      return;
    }
    http.setReuse(false);
    http.setTimeout(10000);
    if (!KEYS_IN_URL) http.setAuthorization(CONSUMER_KEY, CONSUMER_SECRET);

    code = http.GET();
    if (code > 0) break;

    http.end();            // request failed -> try once more, fresh connection
    client.stop();
    if (attempt == 1) Serial.print("(reconnecting) ");
  }

  if (code != 200) {
    Serial.printf("\nError: HTTP %d\n", code);
    if (code == 401) Serial.println("-> Check consumer key / secret (and Read permission)."
                                    " If they are correct, set KEYS_IN_URL = true");
    if (code == 403) Serial.println("-> Blocked by firewall / Cloudflare / security plugin:"
                                    " allow /wp-json/wc/ requests from this device");
    if (code == 404) Serial.println("-> Check STORE_URL, and Permalinks must NOT be 'Plain'");
    if (code < 0)    Serial.println("-> Network/SSL problem: " + http.errorToString(code));
    http.end();
    showError("Store error: " + String(code));
    return;
  }

  String payload = http.getString();
  http.end();

  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["number"] = true;
  filter[0]["total"] = true;
  filter[0]["billing"]["first_name"] = true;
  filter[0]["billing"]["last_name"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload,
                                             DeserializationOption::Filter(filter));
  payload = String();   // free the raw reply before the voice download needs RAM
  if (err) {
    Serial.print("\nJSON error: ");
    Serial.println(err.c_str());
    showError("Bad reply from store");
    return;
  }

  if (errorOnScreen) {
    showScreen(idleLine1, idleLine2);
    errorOnScreen = false;
  }

  JsonArray orders = doc.as<JsonArray>();

  // First run: remember existing orders, don't announce them
  // Stored oldest first, so the oldest order is the first one forgotten
  // when the list is full (otherwise old orders get announced again).
  if (firstCheck) {
    for (int i = (int)orders.size() - 1; i >= 0; i--) markSeen(orders[i]["id"].as<long>());
    firstCheck = false;
    Serial.printf("Ready! Skipped %d existing orders. Waiting for new orders...\n",
                  orders.size());
    showScreen(idleLine1, idleLine2);
    return;
  }

  int newCount = 0;
  for (JsonObject o : orders) {
    if (!isSeen(o["id"].as<long>())) newCount++;
  }

  if (newCount > 1) {
    Serial.printf("\n>>> %d NEW ORDERS RECEIVED! <<<", newCount);
    showScreen(String(newCount) + " new orders!", "NEW!");
    delay(1500);
  }

  // Announce new ones, oldest first
  for (int i = (int)orders.size() - 1; i >= 0; i--) {
    JsonObject o = orders[i];
    long id = o["id"].as<long>();
    if (!isSeen(id)) {
      announceOrder(o);
      markSeen(id);
    }
  }

  if (newCount == 0) {
    Serial.printf(". (%lu ms)\n", millis() - t0);
  }
}

// ===================================================
//  WIFI
// ===================================================
void connectWiFi() {
  Serial.printf("Connecting to WiFi: %s", WIFI_SSID);
  showScreen("Connecting WiFi", "...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (millis() - start > 30000) {        // router down or wrong password
      Serial.println("\nWiFi failed for 30 s - restarting");
      showScreen("WiFi failed", "RESTART");
      delay(2000);
      ESP.restart();
    }
  }
  Serial.println();
  Serial.println("WiFi connected! IP: " + WiFi.localIP().toString());
  showScreen("WiFi connected", "OK");
}

// ===================================================
//  SETUP & LOOP
// ===================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== WooCommerce Order Announcer ===");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // OLED
  Wire.begin(21, 22);
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED not found! Check wiring (SDA=21, SCL=22) and address 0x3C");
  }
  showScreen("Order Announcer", "START");

  // Speaker
  audioOut = new AudioOutputI2S();
  audioOut->SetPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
  audioOut->SetGain(VOLUME);

  voiceBuf = (uint8_t*)malloc(VOICE_BUF_SIZE);
  if (!voiceBuf) Serial.println("Not enough RAM for voice buffer!");

  for (int i = 0; i < MAX_SEEN; i++) seenIds[i] = 0;

  connectWiFi();

  // Skips SSL certificate check - fine for learning/testing.
  // For a final product, use client.setCACert(rootCA) instead.
  client.setInsecure();

  if (TEST_SPEAKER_ON_BOOT) {
    showScreen("Speaker test", "Rs.1499");
    speakOrder(1499);
  }

  checkOrders();
  lastCheckTime = millis();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\nWiFi lost, reconnecting...");
    connectWiFi();
    showScreen(idleLine1, idleLine2);
  }

  if (millis() - lastCheckTime >= CHECK_INTERVAL_MS) {
    lastCheckTime = millis();
    checkOrders();
  }
}
