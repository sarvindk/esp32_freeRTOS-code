#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Update.h>
#include <EEPROM.h>
#include <DHT.h>
#include "time.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// ================= CONFIG =================
#define FW_VERSION "1.0.6"

#define LED_PIN     2
#define BUTTON_PIN  0
#define DHT_PIN     4

#define DHTTYPE DHT11
DHT dht(DHT_PIN, DHTTYPE);

// EEPROM
#define EEPROM_SIZE 512
#define RECORD_SIZE 8   // 4 bytes time + 4 bytes temp

// NTP
#define NTP_SERVER "pool.ntp.org"
#define GMT_OFFSET_SEC 19800
#define DAYLIGHT_OFFSET_SEC 0

// OTA
#define FW_VERSION_URL "https://raw.githubusercontent.com/cofesolution/esp32-ot/main/version.txt"
#define FW_BIN_URL     "https://raw.githubusercontent.com/cofesolution/esp32-ot/main/firmware.bin"

// ================= WIFI =================
const char* ssidList[6] = { "COFE_D","COFE_8451F","COFE_E","COFE_A","COFE_B","COFE_C" };
const char* passList[6] = { "COFE12345D","12345678","COFE12345E","COFE_12345A","COFE12345B","COFE12345C" };


// -------- SYSTEM MODES --------
enum SYSTEM_MODE {
  MODE_NORMAL = 0,
  MODE_WIFI_OFF,
  MODE_LIGHT_SLEEP,
  MODE_DEEP_SLEEP
};

// Global mode variable (used by all tasks)
volatile SYSTEM_MODE currentMode = MODE_NORMAL;
volatile int eepromIndex = 0;

// Task handles
TaskHandle_t wifiTask   = NULL;
TaskHandle_t otaTask    = NULL;
TaskHandle_t sensorTask = NULL;
TaskHandle_t buttonTask = NULL;

// ================= FUNCTIONS =================
void printResetReason() {
  Serial.print("Reset reason: ");
  Serial.println(esp_reset_reason());
}

// Ensure Wi-Fi connection
void ensureWiFiConnected() {
  if (currentMode != MODE_NORMAL) return;

  wl_status_t status = WiFi.status();
  if (status == WL_CONNECTED || status == WL_IDLE_STATUS) return;  // skip if already connected or connecting

  Serial.println("WiFi reconnecting...");
  WiFi.begin(ssidList[0], passList[0]);  // try first network, or your preferred SSID
}



// ================= WIFI TASK =================
void wifiTaskFunc(void *p) {
  while (1) {
    if (WiFi.status() != WL_CONNECTED && currentMode == MODE_NORMAL) {
      Serial.println("Attempting to connect to known Wi-Fi networks...");

      for (int i = 0; i < 6; i++) {
        Serial.print("Trying SSID: ");
        Serial.println(ssidList[i]);

        WiFi.disconnect(true);
        WiFi.begin(ssidList[i], passList[i]);

        int attempt = 0;
        while (WiFi.status() != WL_CONNECTED && attempt < 20) { // 10 sec max
          vTaskDelay(pdMS_TO_TICKS(500));
          attempt++;
        }

        if (WiFi.status() == WL_CONNECTED) {
          Serial.print("Connected to: ");
          Serial.println(ssidList[i]);
          Serial.print("IP: ");
          Serial.println(WiFi.localIP());
          configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET_SEC, NTP_SERVER);
          break; // stop trying other networks
        } else {
          Serial.println("Failed, trying next SSID...");
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}


// ================= OTA TASK =================
void otaTaskFunc(void *p) {
  while (1) {
    if (WiFi.status() == WL_CONNECTED && currentMode == MODE_NORMAL) {
      WiFiClientSecure client;
      client.setInsecure();

      HTTPClient http;
      http.begin(client, FW_BIN_URL);
      int httpCode = http.GET();
      if (httpCode != HTTP_CODE_OK) {
        Serial.println("OTA HTTP failed");
        http.end();
        vTaskDelay(pdMS_TO_TICKS(30000));
        continue;
      }

      int contentLength = http.getSize();
      if (!Update.begin(contentLength)) {
        Serial.println("Not enough space for OTA");
        http.end();
        vTaskDelay(pdMS_TO_TICKS(30000));
        continue;
      }

      WiFiClient *stream = http.getStreamPtr();
      size_t written = Update.writeStream(*stream);

      if (written == contentLength && Update.end()) {
        Serial.println("OTA Success, rebooting...");
        ESP.restart();
      } else {
        Serial.println("OTA Failed");
      }

      http.end();
    }
    vTaskDelay(pdMS_TO_TICKS(30000));
  }
}

// ================= SENSOR + EEPROM =================
void sensorTaskFunc(void *p) {
  while (1) {
    if (currentMode == MODE_NORMAL) {
      float t = dht.readTemperature();
      if (!isnan(t)) {
        time_t now;
        time(&now);

        int addr = eepromIndex * RECORD_SIZE;
        EEPROM.put(addr, now);
        EEPROM.put(addr + 4, t);
        EEPROM.commit();

        Serial.printf("Stored[%d] %ld  %.2f°C\n", eepromIndex, now, t);
        eepromIndex++;
      } else {
        Serial.println("DHT read failed");
      }
    }
    vTaskDelay(pdMS_TO_TICKS(10000));
  }
}

// ================= BUTTON / MODE =================
void buttonTaskFunc(void *p) {
  static uint32_t lastPress = 0;
  while (1) {
    if (digitalRead(BUTTON_PIN) == LOW) {
      if (millis() - lastPress > 1000) {
        lastPress = millis();
        currentMode = (SYSTEM_MODE)((currentMode + 1) % 4);

        Serial.print("Mode changed: ");
        Serial.println(currentMode);

        if (currentMode == MODE_WIFI_OFF) WiFi.disconnect(true);
        if (currentMode == MODE_LIGHT_SLEEP) esp_light_sleep_start();
        if (currentMode == MODE_DEEP_SLEEP) esp_deep_sleep(10 * 1000000);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// ================= SETUP =================
void setup() {
  Serial.begin(115200);

  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  EEPROM.begin(EEPROM_SIZE);  // <--- important!

  dht.begin();                // <--- start sensor

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);

  xTaskCreatePinnedToCore(wifiTaskFunc, "wifi", 4096, NULL, 2, &wifiTask, 0);
  xTaskCreatePinnedToCore(otaTaskFunc, "ota", 6144, NULL, 1, &otaTask, 0);
  xTaskCreatePinnedToCore(sensorTaskFunc, "sensor", 4096, NULL, 1, &sensorTask, 1);
  xTaskCreatePinnedToCore(buttonTaskFunc, "button", 2048, NULL, 1, &buttonTask, 1);
}


// ================= LOOP =================
void loop() {
  ensureWiFiConnected();   // <<< SAFE reconnect

  float temperature = 0.00;
  Serial.print("Stored[8] ");
  Serial.print(temperature);
  Serial.println(" °C");

  delay(5000);
}
