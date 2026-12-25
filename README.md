# ESP32 WooCommerce Order Announcer

Get told about new WooCommerce orders by an ESP32. It checks your store through the WooCommerce REST API and either speaks each new order aloud or prints it to the Serial Monitor.

You don't need to install a plugin or add code to your website, only create a read-only API key.

## Sketches

| Sketch | What it does | Extra hardware |
|---|---|---|
| [`order_serial_monitor`](order_serial_monitor/order_serial_monitor.ino) | Prints the order number, amount and customer name to the Serial Monitor | None |
| [`order_announcement`](order_announcement/order_announcement.ino) | Speaks the order amount in Hindi or English and shows the order on an OLED | MAX98357A amplifier, speaker, 0.91" OLED |

Start with `order_serial_monitor` to check your Wi-Fi and API keys before wiring anything.

## Hardware

- ESP32 board (the pins below are for the DOIT ESP32 DevKit V1)
- For `order_announcement` only:
  - MAX98357A I2S amplifier
  - Speaker (4 or 8 ohm)
  - 0.91" 128x32 I2C OLED (SSD1306, address `0x3C`)

### Wiring for `order_announcement`

| OLED | ESP32 |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SCL | D22 |
| SDA | D21 |

| MAX98357A | ESP32 |
|---|---|
| VIN | VIN (5V) |
| GND | GND |
| BCLK | D26 |
| LRC | D25 |
| DIN | D27 |
| SD, GAIN | Leave unconnected |

Connect the speaker to the amplifier's `+` and `-` terminals.

## Setup

### 1. Install the board and libraries

In the Arduino IDE, install the **esp32** boards package by Espressif (3.x). Then install these from the Library Manager:

| Library | `order_serial_monitor` | `order_announcement` |
|---|:---:|:---:|
| ArduinoJson (v7) by Benoit Blanchon | Yes | Yes |
| Adafruit SSD1306 | | Yes |
| Adafruit GFX Library | | Yes |
| ESP8266Audio (v2.x) by Earle F. Philhower | | Yes |

Despite its name, ESP8266Audio also supports the ESP32.

### 2. Create a WooCommerce API key

1. In WordPress, go to **WooCommerce > Settings > Advanced > REST API**.
2. Click **Add key** and set the permissions to **Read**.
3. Copy the consumer key (`ck_...`) and consumer secret (`cs_...`).

Your permalinks (**Settings > Permalinks**) must not be set to "Plain".

### 3. Fill in your settings

Edit the top of the sketch:

```cpp
const char* WIFI_SSID        = "YOUR_WIFI_NAME";
const char* WIFI_PASSWORD    = "YOUR_WIFI_PASSWORD";

const char* STORE_URL        = "https://yourstore.com";   // no "/" at the end
const char* CONSUMER_KEY     = "ck_xxxxxxxxxxxxxxxxxxxxxxxx";
const char* CONSUMER_SECRET  = "cs_xxxxxxxxxxxxxxxxxxxxxxxx";
```

### 4. Upload

Select **DOIT ESP32 DEVKIT V1** (or your own board), upload the sketch, and open the Serial Monitor at **115200 baud**.

Orders that already exist at startup are skipped. Place a test order to see it work:

```
NEW ORDER #1234 | Rs. 1499.00 | Rahul Sharma
```

## Options

| Setting | Sketch | Default | Meaning |
|---|---|---|---|
| `CHECK_INTERVAL_MS` | Both | `10000` | Time between checks. Use 15000 to 30000 on shared hosting |
| `SHOW_TIMING` | Serial monitor | `true` | Print how long each check takes |
| `VOICE_LANGUAGE` | Announcement | `"hi"` | `"hi"` for Hindi, `"en"` for English |
| `ORDER_STATUSES` | Announcement | `"processing"` | Statuses to announce, for example `"processing,on-hold"` to include bank transfer and cheque orders |
| `VOLUME` | Announcement | `1.0` | 0.1 (quiet) to 1.5 (loud) |
| `TEST_SPEAKER_ON_BOOT` | Announcement | `true` | Speak a sample order at startup |
| `KEYS_IN_URL` | Announcement | `false` | Set to `true` only if you get HTTP 401 with correct keys |

To change the spoken sentence or currency, edit `makeMessage()` in `order_announcement`.

## Troubleshooting

| Problem | What to check |
|---|---|
| HTTP 401 | The API keys and their Read permission. In `order_announcement`, also try `KEYS_IN_URL = true` |
| HTTP 403 | A firewall, Cloudflare or security plugin may be blocking `/wp-json/wc/` |
| HTTP 404 | `STORE_URL`, and that permalinks are not "Plain" |
| Stuck on "Connecting to WiFi" | Wi-Fi name and password. Most ESP32 boards support 2.4 GHz only |
| Beeps instead of a voice | Google text-to-speech could not be reached |
| "OLED not found" | The OLED wiring and its I2C address |
| Sketch too big after adding code | Choose a larger option under **Tools > Partition Scheme**, such as "Huge APP" |

## Security and limitations

- **Never commit your real Wi-Fi password or API keys.** If you do, revoke the key in WooCommerce straight away.
- Use a **Read** key only.
- Both sketches skip SSL certificate checks (`setInsecure()`). For long-term use, replace this with `setCACert()`.
- `order_serial_monitor` sends the API keys in the URL, so they can appear in your server's access logs.
- The voice uses an unofficial Google Translate endpoint, which could change or stop working. The spoken text, including the order amount, is sent to Google. Customer names are not.
- Orders placed while the device is switched off are not announced later.
