/*
  WooCommerce Order Notifier - ESP32 (Serial Monitor, minimal version)
  --------------------------------------------------------------------
  Checks your WooCommerce store every few seconds using the REST API
  and prints every NEW order: Order ID, Amount, Customer Name.

  No plugin or code needed on the website - only API keys.

  Create keys: WordPress Admin -> WooCommerce -> Settings -> Advanced
               -> REST API -> Add key -> Permissions: Read

  Library needed: ArduinoJson (v7) by Benoit Blanchon
  Board: any ESP32 (ESP32 Arduino core 2.x or 3.x)
  Serial Monitor: 115200 baud
*/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

// ================== YOUR SETTINGS ==================
const char* WIFI_SSID        = "YOUR_WIFI_NAME";
const char* WIFI_PASSWORD    = "YOUR_WIFI_PASSWORD";

const char* STORE_URL        = "https://yourstore.com";   // no "/" at the end
const char* CONSUMER_KEY     = "ck_xxxxxxxxxxxxxxxxxxxxxxxx";
const char* CONSUMER_SECRET  = "cs_xxxxxxxxxxxxxxxxxxxxxxxx";

const unsigned long CHECK_INTERVAL_MS = 10000;   // check every 10 s (shared hosting: use 15000-30000)
const bool SHOW_TIMING = true;                   // print how long each check takes
// ===================================================

WiFiClientSecure client;
HTTPClient http;

// Remember order IDs we already announced (400 bytes of RAM)
const int MAX_SEEN = 100;
long seenIds[MAX_SEEN];
int  seenIndex = 0;

bool firstCheck = true;            // on first check, skip existing orders
unsigned long lastCheckTime = 0;

// ---------------------------------------------------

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

void connectWiFi() {
  Serial.printf("Connecting to WiFi: %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.println("WiFi connected! IP: " + WiFi.localIP().toString());
}

void announceOrder(JsonObject order) {
  Serial.printf("\nNEW ORDER #%s | Rs. %s | %s %s\n",
                order["number"] | "?",
                order["total"] | "0",
                order["billing"]["first_name"] | "",
                order["billing"]["last_name"] | "");
}

void checkOrders() {
  // "processing" = COD orders + confirmed online payments (no abandoned carts)
  // First check : up to 100 IDs only, to mark the existing backlog as "seen"
  // Next checks : 20 newest orders, only the fields we need
  String url = String(STORE_URL) +
               "/wp-json/wc/v3/orders?status=processing&orderby=id&order=desc" +
               (firstCheck
                  ? String("&per_page=100&_fields=id")
                  : String("&per_page=20&_fields=id,number,total,billing.first_name,billing.last_name")) +
               "&consumer_key=" + CONSUMER_KEY +
               "&consumer_secret=" + CONSUMER_SECRET;

  unsigned long t0 = millis();

  int code = -1;
  for (int attempt = 1; attempt <= 2; attempt++) {
    if (!http.begin(client, url)) {
      Serial.println("\nCould not start the request");
      return;
    }
    http.setReuse(false);      // fresh connection every check = predictable and reliable
    http.setTimeout(10000);

    code = http.GET();
    if (code > 0) break;       // got a reply from the server

    // Request failed (connection lost / timeout etc.)
    // -> close everything and try once more with a fresh connection
    http.end();
    client.stop();
    if (attempt == 1) Serial.print("(reconnecting) ");
  }

  if (code != 200) {
    Serial.printf("\nError: HTTP %d\n", code);
    if (code == 401) Serial.println("-> Check consumer key / secret (and Read permission)");
    if (code == 404) Serial.println("-> Check STORE_URL, and Settings -> Permalinks must NOT be 'Plain'");
    if (code < 0)    Serial.println("-> Network/SSL problem: " + http.errorToString(code));
    http.end();
    return;
  }

  String payload = http.getString();
  http.end();

  // Keep only the fields we use (saves RAM)
  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["number"] = true;
  filter[0]["total"] = true;
  filter[0]["billing"]["first_name"] = true;
  filter[0]["billing"]["last_name"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload,
                                             DeserializationOption::Filter(filter));
  if (err) {
    Serial.print("\nJSON error: ");
    Serial.println(err.c_str());
    return;
  }

  JsonArray orders = doc.as<JsonArray>();

  // First run: remember existing orders, don't announce them
  if (firstCheck) {
    // oldest first, so old orders are not announced again when the list is full
    for (int i = (int)orders.size() - 1; i >= 0; i--) markSeen(orders[i]["id"].as<long>());
    firstCheck = false;
    Serial.printf("Ready! Skipped %d existing orders. Waiting for new orders...\n",
                  orders.size());
    return;
  }

  // Count new orders
  int newCount = 0;
  for (JsonObject o : orders) {
    if (!isSeen(o["id"].as<long>())) newCount++;
  }

  if (newCount > 1) {
    Serial.printf("\n>>> %d NEW ORDERS RECEIVED! <<<", newCount);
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
    if (SHOW_TIMING) Serial.printf(". (%lu ms)\n", millis() - t0);
    else             Serial.print(".");   // one dot per check = still alive
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== WooCommerce Order Notifier ===");

  for (int i = 0; i < MAX_SEEN; i++) seenIds[i] = 0;

  connectWiFi();

  // Skips SSL certificate check - fine for learning/testing.
  // For a final product, use client.setCACert(rootCA) instead.
  client.setInsecure();

  checkOrders();
  lastCheckTime = millis();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\nWiFi lost, reconnecting...");
    connectWiFi();
  }

  if (millis() - lastCheckTime >= CHECK_INTERVAL_MS) {
    lastCheckTime = millis();
    checkOrders();
  }
}
