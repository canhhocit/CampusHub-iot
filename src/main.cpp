#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <HX711.h>
#include <time.h>

// ===================== CAU HINH KET NOI BACKEND & MQTT =====================
// - Wokwi VS Code + Backend local: "http://host.wokwi.internal:8080"
// - Wokwi Web / Tunnel / Cloud:    "https://your-backend-domain.com"
const char* WIFI_SSID    = "Wokwi-GUEST";
const char* WIFI_PASS    = "";
const char* API_BASE_URL = "http://host.wokwi.internal:8080";
const long  LOCKER_ID    = 1;

// MQTT TLS Broker (Mosquitto port 8883)
const char* MQTT_HOST       = "host.wokwi.internal";
const int   MQTT_PORT       = 8883;
const char* MQTT_USER       = "locker-1";
const char* MQTT_PASS       = "locker-dev-mqtt-pass";
const char* FW_VERSION      = "4.0.0";
#define MQTT_TLS_INSECURE_DEV 1

// 32-byte hex device secret (64 hex chars) - sync with Admin rotate secret
const char* DEFAULT_DEVICE_SECRET_HEX = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";

const unsigned long DEVICE_POLL_INTERVAL_MS      = 5000;  // HTTP fallback interval when MQTT disconnected
const unsigned long COMPARTMENT_SYNC_INTERVAL_MS = 15000;
const unsigned long TELEMETRY_INTERVAL_MS        = 10000;
const unsigned long TAMPER_CHECK_INTERVAL_MS     = 1500;
const unsigned long MQTT_RECONNECT_INTERVAL_MS   = 5000;

// ===================== CAU HINH PHAN CUNG v3 (5 NGAN) =====================
#define BUZZER_PIN       15
#define SHARED_SCK_PIN   5

// Chuoi 2 IC 74HC595: sr_led (LED 1..4) -> sr_ctrl (LED 5 + 4 hang Keypad)
#define HC595_DS_PIN     2
#define HC595_SHCP_PIN   12
#define HC595_STCP_PIN   0

// IC 74HC165 doc 5 cong tac cua (sw1..sw5 -> D0..D4)
#define HC165_PL_PIN     14
#define HC165_CP_PIN     27
#define HC165_Q7_PIN     26

// Nguong cam bien can & Timeout
const float WEIGHT_THRESHOLD_KG      = 0.05;
const float WEIGHT_TAMPER_DROP_KG    = 0.15;
const float WEIGHT_SETTLE_TOL_KG     = 0.03;
const float HX711_CAL_FACTOR         = 420.0;
const unsigned long SESSION_TIMEOUT_MS = 60000; // Tu dong khoa lai sau 60s
const unsigned long DOOR_AJAR_WARN_MS  = 45000; // Canh bao ho cua sau 45s

// Keypad 4x4: 4 hang noi sr_ctrl (Q2..Q5), 4 cot doc truc tiep ESP32
const byte ROWS = 4;
const byte COLS = 4;
char keys[ROWS][COLS] = {
  {'1', '2', '3', 'A'},
  {'4', '5', '6', 'B'},
  {'7', '8', '9', 'C'},
  {'*', '0', '#', 'D'}
};
const byte colPins[COLS] = {25, 33, 32, 23};

LiquidCrystal_I2C lcd(0x27, 20, 4);
WiFiClientSecure mqttNetClient;
PubSubClient mqttClient(mqttNetClient);
Preferences prefs;

// ===================== CAU TRUC 5 NGAN TU =====================
const int NUM_COMPARTMENTS = 5;

struct Compartment {
  int id;
  long backendId;
  String backendCode;
  bool occupied;
  int servoPin;
  int dtPin;
  Servo servo;
  HX711 scale;
  float lastKnownWeightKg;
  unsigned long lastTamperAlertMs;
};

Compartment compartments[NUM_COMPARTMENTS] = {
  {1, 1, "A1", false, 18, 34, Servo(), HX711(), 0.0f, 0},
  {2, 2, "A2", false, 19, 35, Servo(), HX711(), 0.0f, 0},
  {3, 3, "A3", false, 17, 36, Servo(), HX711(), 0.0f, 0},
  {4, 4, "A4", false, 4,  39, Servo(), HX711(), 0.0f, 0},
  {5, 5, "A5", false, 16, 13, Servo(), HX711(), 0.0f, 0}
};

// ===================== TRANG THAI HE THONG =====================
enum SystemState {
  STATE_IDLE,
  STATE_INPUT_ORDER,
  STATE_INPUT_PIN,
  STATE_INPUT_OFFLINE_OTP,
  STATE_DOOR_OPEN
};

enum ActionMode {
  MODE_NONE,
  MODE_DEPOSIT,
  MODE_PICKUP,
  MODE_RETURN
};

SystemState currentState = STATE_IDLE;
ActionMode currentMode = MODE_NONE;
String inputBuffer = "";
int activeIdx = -1;
bool doorWasOpened = false;
bool doorAjarReported = false;
bool activeOfflineMode = false;
long activeOfflineStep = 0;
float activeInitialWeightKg = 0.0f;
unsigned long sessionStartTime = 0;

String activeSessionToken = "";
String lastHandledSessionToken = "";
String activeOrderNumber = "";
String activeProductTitle = "";

unsigned long lastLedBlink = 0;
unsigned long lastSensorRead = 0;
unsigned long lastDevicePoll = 0;
unsigned long lastCompartmentSync = 0;
unsigned long lastTelemetryPublish = 0;
unsigned long lastTamperCheck = 0;
unsigned long lastMqttReconnect = 0;
bool blinkState = false;
int errorLedIdx = -1;
bool ntpSynced = false;

byte srLedByte = 0;
byte srCtrlByte = 0x3C;

// Forward declarations
void showIdleScreen();
void syncCompartmentsFromServer();
void openHardwareSession(int idx, ActionMode mode, const String& sessionToken,
                         const String& orderNum, const String& prodTitle, bool fromWeb);

// ===================== TIEN ICH PHAN CUNG =====================
void flushShiftRegisters() {
  digitalWrite(HC595_STCP_PIN, LOW);
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, srCtrlByte);
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, srLedByte);
  digitalWrite(HC595_STCP_PIN, HIGH);
}

void setCompartmentLED(int idx, bool greenOn, bool redOn) {
  if (idx < 4) {
    int gBit = idx * 2;
    int rBit = idx * 2 + 1;
    bitWrite(srLedByte, gBit, greenOn ? 1 : 0);
    bitWrite(srLedByte, rBit, redOn ? 1 : 0);
  } else if (idx == 4) {
    bitWrite(srCtrlByte, 0, greenOn ? 1 : 0);
    bitWrite(srCtrlByte, 1, redOn ? 1 : 0);
  }
}

void updateStatusLEDs() {
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (errorLedIdx == i) {
      setCompartmentLED(i, false, blinkState);
    } else if (currentState == STATE_DOOR_OPEN && activeIdx == i) {
      setCompartmentLED(i, blinkState, false);
    } else if (compartments[i].occupied) {
      setCompartmentLED(i, false, true);
    } else {
      setCompartmentLED(i, true, false);
    }
  }
  flushShiftRegisters();
}

byte readSwitches165() {
  digitalWrite(HC165_PL_PIN, LOW);
  delayMicroseconds(5);
  digitalWrite(HC165_PL_PIN, HIGH);

  byte data = 0;
  for (int i = 7; i >= 0; i--) {
    if (digitalRead(HC165_Q7_PIN) == HIGH) {
      data |= (1 << i);
    }
    digitalWrite(HC165_CP_PIN, HIGH);
    delayMicroseconds(2);
    digitalWrite(HC165_CP_PIN, LOW);
  }
  return data;
}

bool isDoorOpen(int idx) {
  byte sw = readSwitches165();
  return ((sw >> idx) & 0x01) == 0;
}

float readWeightKg(int idx) {
  if (compartments[idx].scale.wait_ready_timeout(200)) {
    float kg = compartments[idx].scale.get_units(3);
    return (kg < 0.0f) ? 0.0f : kg;
  }
  return 0.0f;
}

float readStableWeightKg(int idx, bool& isStable) {
  isStable = false;
  float lastAvg = 0.0f;
  for (int attempt = 0; attempt < 3; attempt++) {
    float minW = 9999.0f;
    float maxW = -9999.0f;
    float sum = 0.0f;
    for (int s = 0; s < 5; s++) {
      float w = readWeightKg(idx);
      if (w < minW) minW = w;
      if (w > maxW) maxW = w;
      sum += w;
      delay(80);
    }
    lastAvg = sum / 5.0f;
    if ((maxW - minW) <= WEIGHT_SETTLE_TOL_KG) {
      isStable = true;
      return lastAvg;
    }
  }
  return lastAvg;
}

char scanKeypad() {
  for (int r = 0; r < ROWS; r++) {
    srCtrlByte |= 0x3C;
    bitWrite(srCtrlByte, r + 2, 0);
    flushShiftRegisters();
    delayMicroseconds(100);

    for (int c = 0; c < COLS; c++) {
      if (digitalRead(colPins[c]) == LOW) {
        delay(25);
        if (digitalRead(colPins[c]) == LOW) {
          char k = keys[r][c];
          while (digitalRead(colPins[c]) == LOW) { delay(10); }
          srCtrlByte |= 0x3C;
          flushShiftRegisters();
          return k;
        }
      }
    }
  }
  srCtrlByte |= 0x3C;
  flushShiftRegisters();
  return 0;
}

void beep(int freq, int durationMs) {
  tone(BUZZER_PIN, freq, durationMs);
}

void beepSuccess() {
  beep(1500, 90); delay(110); beep(2000, 120);
}

void beepError() {
  beep(500, 150); delay(170); beep(400, 220);
}

void beepTamperAlarm() {
  for (int i = 0; i < 3; i++) {
    beep(2400, 120);
    delay(150);
  }
}

void printLine(int row, const String& text) {
  lcd.setCursor(0, row);
  String padded = text;
  while (padded.length() < 20) padded += " ";
  lcd.print(padded.substring(0, 20));
}

void lockCompartment(int idx) {
  if (idx >= 0 && idx < NUM_COMPARTMENTS) {
    compartments[idx].servo.write(0);
  }
}

void unlockCompartment(int idx) {
  if (idx >= 0 && idx < NUM_COMPARTMENTS) {
    compartments[idx].servo.write(90);
  }
}

int findCompartmentIndex(long backendId, const String& backendCode) {
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (backendId > 0 && compartments[i].backendId == backendId) return i;
  }
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (backendCode.length() > 0 && compartments[i].backendCode.equalsIgnoreCase(backendCode)) return i;
  }
  for (int k = backendCode.length() - 1; k >= 0; k--) {
    if (isDigit(backendCode[k])) {
      int num = backendCode[k] - '1';
      if (num >= 0 && num < NUM_COMPARTMENTS) return num;
      break;
    }
  }
  return 0;
}

// ===================== CRYPTO & NVS OFFLINE QUEUE =====================
bool hexToBytes(const String& hex, uint8_t* out, size_t expectedLen) {
  if (hex.length() != expectedLen * 2) return false;
  for (size_t i = 0; i < expectedLen; i++) {
    char c1 = hex[i * 2];
    char c2 = hex[i * 2 + 1];
    auto hexVal = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    int v1 = hexVal(c1);
    int v2 = hexVal(c2);
    if (v1 < 0 || v2 < 0) return false;
    out[i] = (uint8_t)((v1 << 4) | v2);
  }
  return true;
}

static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

void sha256Raw(const uint8_t* data, size_t len, uint8_t out[32]) {
  static const uint32_t k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
  };
  uint32_t h[8] = {
    0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
  };
  size_t paddedLen = ((len + 9 + 63) / 64) * 64;
  uint8_t* buf = (uint8_t*)calloc(paddedLen, 1);
  if (!buf) return;
  memcpy(buf, data, len);
  buf[len] = 0x80;
  uint64_t bitLen = (uint64_t)len * 8ULL;
  for (int i = 0; i < 8; i++) buf[paddedLen - 1 - i] = (uint8_t)((bitLen >> (i * 8)) & 0xFF);

  for (size_t chunk = 0; chunk < paddedLen; chunk += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
      w[i] = ((uint32_t)buf[chunk + i*4] << 24) | ((uint32_t)buf[chunk + i*4 + 1] << 16)
           | ((uint32_t)buf[chunk + i*4 + 2] << 8) | (uint32_t)buf[chunk + i*4 + 3];
    }
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
      uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
      w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
    for (int i = 0; i < 64; i++) {
      uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      uint32_t ch = (e & f) ^ ((~e) & g);
      uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
      uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = S0 + maj;
      hh = g; g = f; f = e; e = d + temp1; d = c; c = b; b = a; a = temp1 + temp2;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
  }
  free(buf);
  for (int i = 0; i < 8; i++) {
    out[i*4]   = (uint8_t)(h[i] >> 24);
    out[i*4+1] = (uint8_t)(h[i] >> 16);
    out[i*4+2] = (uint8_t)(h[i] >> 8);
    out[i*4+3] = (uint8_t)(h[i]);
  }
}

String computeOfflineOtp6(const uint8_t* secret, size_t secretLen, long lockerId,
                          int compIdx1Based, int actionCode, long step) {
  String payload = String(lockerId) + ":" + String(compIdx1Based) + ":" + String(actionCode) + ":" + String(step);
  uint8_t kIpad[64];
  uint8_t kOpad[64];
  uint8_t keyBuf[32];
  memset(kIpad, 0x36, 64);
  memset(kOpad, 0x5C, 64);

  const uint8_t* kPtr = secret;
  size_t kLen = secretLen;
  if (kLen > 64) {
    sha256Raw(secret, secretLen, keyBuf);
    kPtr = keyBuf;
    kLen = 32;
  }
  for (size_t i = 0; i < kLen; i++) {
    kIpad[i] ^= kPtr[i];
    kOpad[i] ^= kPtr[i];
  }

  size_t pLen = payload.length();
  uint8_t* innerBuf = (uint8_t*)malloc(64 + pLen);
  memcpy(innerBuf, kIpad, 64);
  memcpy(innerBuf + 64, payload.c_str(), pLen);
  uint8_t innerHash[32];
  sha256Raw(innerBuf, 64 + pLen, innerHash);
  free(innerBuf);

  uint8_t outerBuf[96];
  memcpy(outerBuf, kOpad, 64);
  memcpy(outerBuf + 64, innerHash, 32);
  uint8_t hmac[32];
  sha256Raw(outerBuf, 96, hmac);

  int offset = hmac[31] & 0x0F;
  uint32_t binary = ((uint32_t)(hmac[offset] & 0x7F) << 24)
                  | ((uint32_t)(hmac[offset + 1] & 0xFF) << 16)
                  | ((uint32_t)(hmac[offset + 2] & 0xFF) << 8)
                  | ((uint32_t)(hmac[offset + 3] & 0xFF));
  uint32_t otp = binary % 1000000UL;

  char buf[7];
  snprintf(buf, sizeof(buf), "%06lu", (unsigned long)otp);
  return String(buf);
}

bool isOtpAlreadyUsed(const String& code, long step) {
  prefs.begin("otp_used", true);
  String lastCode = prefs.getString("last_code", "");
  long lastStep = prefs.getLong("last_step", 0);
  prefs.end();
  return (lastCode == code && lastStep == step);
}

void markOtpUsed(const String& code, long step) {
  prefs.begin("otp_used", false);
  prefs.putString("last_code", code);
  prefs.putLong("last_step", step);
  prefs.end();
}

bool verifyOfflineOtpCode(const String& code8, int& outCompIdx0, ActionMode& outMode, long& outStep) {
  if (code8.length() != 8) return false;
  int comp1 = code8[0] - '0';
  int actionCode = code8[1] - '0';
  if (comp1 < 1 || comp1 > NUM_COMPARTMENTS || actionCode < 1 || actionCode > 3) return false;

  time_t nowSec = time(nullptr);
  if (nowSec < 1700000000L) {
    Serial.println("[OFFLINE OTP] RTC/NTP time not synced yet!");
    return false;
  }

  prefs.begin("cfg", true);
  String secretHex = prefs.getString("secret", DEFAULT_DEVICE_SECRET_HEX);
  prefs.end();

  uint8_t secretBytes[32];
  if (!hexToBytes(secretHex, secretBytes, 32)) return false;

  String provided6 = code8.substring(2);
  long currentStep = (long)(nowSec / 180L);

  for (long d = -1; d <= 1; d++) {
    long candidateStep = currentStep + d;
    String expected6 = computeOfflineOtp6(secretBytes, 32, LOCKER_ID, comp1, actionCode, candidateStep);
    if (expected6 == provided6) {
      if (isOtpAlreadyUsed(code8, candidateStep)) {
        Serial.println("[OFFLINE OTP] Replay blocked!");
        return false;
      }
      outCompIdx0 = comp1 - 1;
      outStep = candidateStep;
      outMode = (actionCode == 1) ? MODE_DEPOSIT : ((actionCode == 3) ? MODE_RETURN : MODE_PICKUP);
      return true;
    }
  }
  return false;
}

void enqueueOfflineEventNvs(const String& eventJson) {
  prefs.begin("evt_q", false);
  int head = prefs.getInt("head", 0);
  int count = prefs.getInt("count", 0);
  int writeIdx = (head + count) % 20;
  if (count >= 20) {
    head = (head + 1) % 20;
    prefs.putInt("head", head);
  } else {
    count++;
    prefs.putInt("count", count);
  }
  String key = "e" + String(writeIdx);
  prefs.putString(key.c_str(), eventJson);
  prefs.end();
  Serial.printf("[NVS QUEUE] Enqueued event (%d in queue)\n", count);
}

// ===================== HIEN THI MAN HINH =====================
void showIdleScreen() {
  String netMark = mqttClient.connected() ? "MQTT" : ((WiFi.status() == WL_CONNECTED) ? "HTTP" : "OFF");
  printLine(0, "CAMPUSHUB [" + netMark + "]");
  String row1 = "";
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    row1 += String(i + 1) + (compartments[i].occupied ? ":X " : ":O ");
  }
  printLine(1, row1);
  printLine(2, "[A]Gui [B]Nhan [C]Tra");
  printLine(3, "[#]OfflineOTP [D]Test");
}

void showOrderInputScreen() {
  String title = (currentMode == MODE_RETURN) ? "TRA DO: NHAP MA DON" : "GUI DO: NHAP MA DON";
  printLine(0, title);
  printLine(1, "Nhap so don + [#]");
  printLine(2, "> " + inputBuffer);
  printLine(3, "[*] Huy   [#] OK");
}

void showPinInputScreen() {
  printLine(0, "NHAN DO: NHAP PIN");
  printLine(1, "Nhap PIN 6 so + [#]");
  printLine(2, "> " + inputBuffer);
  printLine(3, "[*] Huy   [#] OK");
}

void showOfflineOtpScreen() {
  printLine(0, "OFFLINE OTP (8 SO)");
  printLine(1, "Nhap ma 8 so + [#]");
  printLine(2, "> " + inputBuffer);
  printLine(3, "[*] Huy   [#] OK");
}

// ===================== HTTP CLIENT HELPER =====================
bool httpRequest(const String& method, const String& path, const String& payload,
                 int& statusCode, String& responseBody) {
  if (WiFi.status() != WL_CONNECTED) {
    statusCode = -1;
    responseBody = "{\"message\":\"Mat ket noi WiFi\"}";
    return false;
  }

  String url = String(API_BASE_URL) + path;
  HTTPClient http;
  WiFiClientSecure secureClient;
  bool begun = false;

  if (url.startsWith("https://")) {
    secureClient.setInsecure();
    begun = http.begin(secureClient, url);
  } else {
    begun = http.begin(url);
  }

  if (!begun) {
    statusCode = -2;
    responseBody = "{\"message\":\"URL khong hop le\"}";
    return false;
  }

  http.setTimeout(6000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json");

  if (method == "GET") {
    statusCode = http.GET();
  } else if (method == "POST") {
    statusCode = http.POST(payload);
  } else {
    statusCode = http.sendRequest(method.c_str(), payload);
  }

  if (statusCode > 0) {
    responseBody = http.getString();
  } else {
    responseBody = "{\"message\":\"Khong ket noi duoc Server\"}";
  }
  http.end();
  return statusCode > 0;
}

String extractErrorMessage(const String& body, const String& fallback) {
  JsonDocument doc;
  if (!deserializeJson(doc, body)) {
    const char* msg = doc["message"];
    if (msg && strlen(msg) > 0) return String(msg);
  }
  return fallback;
}

// ===================== MQTT PUBLISH & EVENT FLUSH =====================
String buildEventJson(const String& eventType, int idx, const String& actionType,
                      float weightKg, float initialWeightKg, long otpStep) {
  JsonDocument doc;
  time_t nowSec = time(nullptr);
  String evtId = "evt-" + String(LOCKER_ID) + "-" + String((unsigned long)nowSec) + "-" + String(millis() % 100000);
  doc["eventId"] = evtId;
  doc["eventType"] = eventType;
  doc["compartmentCode"] = (idx >= 0 && idx < NUM_COMPARTMENTS) ? compartments[idx].backendCode : "";
  if (actionType.length() > 0) doc["actionType"] = actionType;
  doc["weightKg"] = roundf(weightKg * 100.0f) / 100.0f;
  if (initialWeightKg > 0.0f) doc["initialWeightKg"] = roundf(initialWeightKg * 100.0f) / 100.0f;
  doc["occurredAt"] = (long)nowSec;
  if (otpStep > 0) doc["otpStep"] = otpStep;
  String out;
  serializeJson(doc, out);
  return out;
}

void publishOrQueueEvent(const String& eventType, int idx, const String& actionType,
                         float weightKg, float initialWeightKg = 0.0f, long otpStep = 0) {
  String payload = buildEventJson(eventType, idx, actionType, weightKg, initialWeightKg, otpStep);
  String topic = "campushub/lockers/" + String(LOCKER_ID) + "/events";
  if (mqttClient.connected() && mqttClient.publish(topic.c_str(), payload.c_str(), false)) {
    Serial.printf("[MQTT EVENT] Published %s\n", eventType.c_str());
    return;
  }
  enqueueOfflineEventNvs(payload);
}

void flushQueuedEvents() {
  if (WiFi.status() != WL_CONNECTED) return;

  prefs.begin("evt_q", false);
  int head = prefs.getInt("head", 0);
  int count = prefs.getInt("count", 0);
  if (count <= 0) {
    prefs.end();
    return;
  }

  String topic = "campushub/lockers/" + String(LOCKER_ID) + "/events";
  while (count > 0) {
    String key = "e" + String(head);
    String evtJson = prefs.getString(key.c_str(), "");
    bool sent = false;

    if (evtJson.length() > 0) {
      if (mqttClient.connected()) {
        sent = mqttClient.publish(topic.c_str(), evtJson.c_str(), false);
      } else {
        int code = 0;
        String body;
        String batch = "[" + evtJson + "]";
        String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/events/sync";
        sent = (httpRequest("POST", path, batch, code, body) && code == 200);
      }
    } else {
      sent = true;
    }

    if (!sent) break;
    prefs.remove(key.c_str());
    head = (head + 1) % 20;
    count--;
    prefs.putInt("head", head);
    prefs.putInt("count", count);
  }
  prefs.end();
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  JsonDocument doc;
  if (deserializeJson(doc, msg)) return;

  String cmdType = String(doc["commandType"] | "");
  String token   = String(doc["sessionToken"] | "");

  if (cmdType == "TIME_SYNC") {
    long epoch = doc["epochSec"] | 0L;
    if (epoch > 1700000000L) {
      struct timeval tv = { .tv_sec = (time_t)epoch, .tv_usec = 0 };
      settimeofday(&tv, nullptr);
      ntpSynced = true;
    }
    return;
  }

  if (cmdType == "SYNC_COMPARTMENTS") {
    syncCompartmentsFromServer();
    return;
  }

  if (cmdType == "OPEN_COMPARTMENT" && currentState == STATE_IDLE) {
    if (token.length() == 0 || token == lastHandledSessionToken) return;
    long compId = doc["compartmentId"] | 0L;
    String compCode = String(doc["compartmentCode"] | "");
    String actionType = String(doc["actionType"] | "");
    String orderNum = String(doc["orderNumber"] | "");
    String prodTitle = String(doc["productTitle"] | "");

    int idx = findCompartmentIndex(compId, compCode);
    ActionMode mode = MODE_PICKUP;
    if (actionType == "SELLER_DEPOSIT") mode = MODE_DEPOSIT;
    else if (actionType == "RETURN_DEPOSIT") mode = MODE_RETURN;

    openHardwareSession(idx, mode, token, orderNum, prodTitle, true);
  }
}

void ensureMqttConnected() {
  if (WiFi.status() != WL_CONNECTED || mqttClient.connected()) return;

#if MQTT_TLS_INSECURE_DEV
  mqttNetClient.setInsecure();
#endif
  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(1024);

  String clientId = "campushub-locker-" + String(LOCKER_ID);
  String statusTopic = "campushub/lockers/" + String(LOCKER_ID) + "/status";
  String lwtPayload = "{\"online\":false}";

  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASS,
                         statusTopic.c_str(), 1, true, lwtPayload.c_str())) {
    String cmdTopic = "campushub/lockers/" + String(LOCKER_ID) + "/cmd";
    mqttClient.subscribe(cmdTopic.c_str(), 1);

    JsonDocument st;
    st["online"] = true;
    st["rssi"] = WiFi.RSSI();
    st["uptimeSec"] = millis() / 1000;
    st["ts"] = (long)time(nullptr);
    st["fw"] = FW_VERSION;
    String stJson;
    serializeJson(st, stJson);
    mqttClient.publish(statusTopic.c_str(), stJson.c_str(), true);
    Serial.println("[MQTT] Connected TLS & subscribed cmd");
    flushQueuedEvents();
    if (currentState == STATE_IDLE) showIdleScreen();
  }
}

void publishTelemetrySnapshot() {
  if (!mqttClient.connected()) return;
  JsonDocument doc;
  doc["ts"] = (long)time(nullptr);
  JsonArray arr = doc["compartments"].to<JsonArray>();
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["code"] = compartments[i].backendCode;
    o["occupied"] = compartments[i].occupied;
    o["doorOpen"] = isDoorOpen(i);
    o["weightKg"] = roundf(compartments[i].lastKnownWeightKg * 100.0f) / 100.0f;
  }
  String out;
  serializeJson(doc, out);
  String topic = "campushub/lockers/" + String(LOCKER_ID) + "/telemetry";
  mqttClient.publish(topic.c_str(), out.c_str(), false);
}

// ===================== DONG BO TU & POLLING LENH WEBAPP =====================
void syncCompartmentsFromServer() {
  int code = 0;
  String body;
  String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/compartments";
  if (!httpRequest("GET", path, "", code, body) || code != 200) {
    return;
  }

  JsonDocument doc;
  if (deserializeJson(doc, body)) return;

  JsonArray arr = doc.as<JsonArray>();
  int i = 0;
  for (JsonObject obj : arr) {
    if (i >= NUM_COMPARTMENTS) break;
    compartments[i].backendId = obj["id"] | (long)(i + 1);
    String codeFallback = "A" + String(i + 1);
    const char* rawCode = obj["code"] | "";
    compartments[i].backendCode = (rawCode && strlen(rawCode) > 0) ? String(rawCode) : codeFallback;
    String st = String(obj["status"] | "AVAILABLE");
    compartments[i].occupied = (st == "OCCUPIED" || st == "RESERVED");
    if (compartments[i].occupied) {
      compartments[i].lastKnownWeightKg = readWeightKg(i);
    } else {
      compartments[i].lastKnownWeightKg = 0.0f;
    }
    i++;
  }
  if (currentState == STATE_IDLE) {
    showIdleScreen();
    updateStatusLEDs();
  }
}

void openHardwareSession(int idx, ActionMode mode, const String& sessionToken,
                         const String& orderNum, const String& prodTitle, bool fromWeb) {
  activeIdx = idx;
  currentMode = mode;
  activeSessionToken = sessionToken;
  lastHandledSessionToken = sessionToken;
  activeOrderNumber = orderNum;
  activeProductTitle = prodTitle;
  doorWasOpened = isDoorOpen(activeIdx);
  doorAjarReported = false;
  activeOfflineMode = false;
  activeOfflineStep = 0;
  sessionStartTime = millis();

  if (mode == MODE_PICKUP) {
    bool stable = false;
    activeInitialWeightKg = readStableWeightKg(activeIdx, stable);
  } else {
    activeInitialWeightKg = 0.0f;
  }

  if (fromWeb) {
    printLine(0, "WEB XAC THUC OK!");
    printLine(1, "Mo ngan " + compartments[activeIdx].backendCode);
    printLine(2, prodTitle.length() > 0 ? prodTitle : orderNum);
    printLine(3, "Dang mo chot...");
    beepSuccess();
    delay(1000);
  } else {
    beepSuccess();
  }

  unlockCompartment(activeIdx);
  currentState = STATE_DOOR_OPEN;
  updateStatusLEDs();
  Serial.printf("[PHA 1] Mo Ngan %d (%s) | Session=%s | FromWeb=%d\n",
                compartments[activeIdx].id, compartments[activeIdx].backendCode.c_str(),
                sessionToken.c_str(), fromWeb ? 1 : 0);
}

void pollWebappCommand() {
  int code = 0;
  String body;
  String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/device/commands";
  if (!httpRequest("GET", path, "", code, body) || code != 200) {
    return;
  }

  JsonDocument doc;
  if (deserializeJson(doc, body)) return;
  if (!(doc["hasCommand"] | false)) return;

  String cmdType = String(doc["commandType"] | "");
  String token   = String(doc["sessionToken"] | "");
  if (token.length() == 0 || token == lastHandledSessionToken) return;

  if (cmdType == "OPEN_COMPARTMENT" && currentState == STATE_IDLE) {
    long compId = doc["compartmentId"] | 0L;
    String compCode = String(doc["compartmentCode"] | "");
    String actionType = String(doc["actionType"] | "");
    String orderNum = String(doc["orderNumber"] | "");
    String prodTitle = String(doc["productTitle"] | "");

    int idx = findCompartmentIndex(compId, compCode);
    ActionMode mode = MODE_PICKUP;
    if (actionType == "SELLER_DEPOSIT") mode = MODE_DEPOSIT;
    else if (actionType == "RETURN_DEPOSIT") mode = MODE_RETURN;

    openHardwareSession(idx, mode, token, orderNum, prodTitle, true);
  }
}

// ===================== CHUC NANG D: CHAN DOAN 5 NGAN =====================
void showDiagnosticScreen() {
  beep(1400, 60);
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    float w = readWeightKg(i);
    bool open = isDoorOpen(i);
    printLine(0, "KIEM TRA NGAN " + compartments[i].backendCode);
    printLine(1, String("Trang thai: ") + (compartments[i].occupied ? "CO DO" : "TRONG"));
    char buf[21];
    snprintf(buf, sizeof(buf), "Can nang: %.2f kg", w);
    printLine(2, String(buf));
    printLine(3, String("Cua: ") + (open ? "DANG MO" : "DA DONG"));
    delay(1500);
  }
  showIdleScreen();
}

// ===================== PHA 1: XAC THUC VOI BACKEND / OFFLINE OTP =====================
void handleVerifyPin() {
  if (inputBuffer.length() != 6) {
    beepError();
    printLine(3, "Can du 6 chu so!");
    delay(1100);
    showPinInputScreen();
    return;
  }

  printLine(3, "Dang xac thuc PIN...");
  JsonDocument reqDoc;
  reqDoc["pinCode"] = inputBuffer;
  String payload;
  serializeJson(reqDoc, payload);

  int code = 0;
  String body;
  String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/sessions/pickup";
  httpRequest("POST", path, payload, code, body);

  if (code == 200) {
    JsonDocument resDoc;
    deserializeJson(resDoc, body);
    long compId = resDoc["compartmentId"] | 0L;
    String compCode = String(resDoc["compartmentCode"] | "");
    String token = String(resDoc["sessionToken"] | "");
    String orderNum = String(resDoc["orderNumber"] | "");
    String prodTitle = String(resDoc["productTitle"] | "");

    int idx = findCompartmentIndex(compId, compCode);
    openHardwareSession(idx, MODE_PICKUP, token, orderNum, prodTitle, false);
  } else {
    beepError();
    String err = extractErrorMessage(body, "Sai ma PIN!");
    printLine(2, err.substring(0, 20));
    printLine(3, "Thu lai hoac bam [*]");
    inputBuffer = "";
    delay(1400);
    showPinInputScreen();
  }
}

void handleVerifyDepositOrder(const String& orderInput) {
  if (orderInput.length() < 4) {
    beepError();
    printLine(3, "Nhap it nhat 4 ky tu!");
    delay(1100);
    showOrderInputScreen();
    return;
  }

  printLine(3, "Dang xac thuc don...");
  JsonDocument reqDoc;
  reqDoc["orderNumber"] = orderInput;
  String payload;
  serializeJson(reqDoc, payload);

  int code = 0;
  String body;
  String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/sessions/deposit";
  httpRequest("POST", path, payload, code, body);

  if (code == 200) {
    JsonDocument resDoc;
    deserializeJson(resDoc, body);
    long compId = resDoc["compartmentId"] | 0L;
    String compCode = String(resDoc["compartmentCode"] | "");
    String token = String(resDoc["sessionToken"] | "");
    String orderNum = String(resDoc["orderNumber"] | "");
    String prodTitle = String(resDoc["productTitle"] | "");
    String actionType = String(resDoc["actionType"] | "");
    ActionMode mode = (actionType == "RETURN_DEPOSIT") ? MODE_RETURN : MODE_DEPOSIT;

    int idx = findCompartmentIndex(compId, compCode);
    openHardwareSession(idx, mode, token, orderNum, prodTitle, false);
  } else {
    beepError();
    String err = extractErrorMessage(body, "Khong tim thay don!");
    printLine(2, err.substring(0, 20));
    printLine(3, "Thu lai hoac bam [*]");
    inputBuffer = "";
    delay(1400);
    showOrderInputScreen();
  }
}

void handleVerifyOfflineOtp() {
  if (inputBuffer.length() != 8) {
    beepError();
    printLine(3, "Can du 8 chu so!");
    delay(1100);
    showOfflineOtpScreen();
    return;
  }

  int idx = -1;
  ActionMode mode = MODE_NONE;
  long matchedStep = 0;
  if (verifyOfflineOtpCode(inputBuffer, idx, mode, matchedStep)) {
    markOtpUsed(inputBuffer, matchedStep);
    activeIdx = idx;
    currentMode = mode;
    activeSessionToken = "";
    activeOrderNumber = "OFFLINE-OTP";
    activeProductTitle = compartments[idx].backendCode;
    doorWasOpened = isDoorOpen(activeIdx);
    doorAjarReported = false;
    activeOfflineMode = true;
    activeOfflineStep = matchedStep;
    sessionStartTime = millis();
    activeInitialWeightKg = (mode == MODE_PICKUP) ? readWeightKg(activeIdx) : 0.0f;

    beepSuccess();
    printLine(0, "OFFLINE OTP HOP LE!");
    printLine(1, "Mo ngan " + compartments[activeIdx].backendCode);
    unlockCompartment(activeIdx);
    currentState = STATE_DOOR_OPEN;
    updateStatusLEDs();
  } else {
    beepError();
    printLine(2, "Ma OTP khong hop le");
    printLine(3, "Hoac da su dung!");
    inputBuffer = "";
    delay(1500);
    showOfflineOtpScreen();
  }
}

// ===================== PHA 2: CAM BIEN CAN & XAC NHAN BACKEND =====================
void abortSession(const String& reason) {
  lockCompartment(activeIdx);
  beepError();
  printLine(3, reason);

  if (!activeOfflineMode && activeSessionToken.length() > 0) {
    int code = 0;
    String body;
    String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/sessions/" + activeSessionToken + "/cancel";
    httpRequest("POST", path, "{}", code, body);
  }

  delay(1400);
  activeSessionToken = "";
  activeOfflineMode = false;
  currentState = STATE_IDLE;
  currentMode = MODE_NONE;
  activeIdx = -1;
  syncCompartmentsFromServer();
  showIdleScreen();
  updateStatusLEDs();
}

void confirmWithBackend(bool sensorDetected, float weightKg, bool weightStable) {
  if (activeOfflineMode) {
    lockCompartment(activeIdx);
    compartments[activeIdx].occupied = (currentMode == MODE_DEPOSIT || currentMode == MODE_RETURN);
    compartments[activeIdx].lastKnownWeightKg = compartments[activeIdx].occupied ? weightKg : 0.0f;
    String act = (currentMode == MODE_DEPOSIT) ? "SELLER_DEPOSIT"
               : ((currentMode == MODE_RETURN) ? "RETURN_DEPOSIT" : "BUYER_PICKUP");
    publishOrQueueEvent("OFFLINE_ACTION_SYNC", activeIdx, act, weightKg, activeInitialWeightKg, activeOfflineStep);

    beepSuccess();
    printLine(0, "OFFLINE HOAN TAT!");
    printLine(1, "Ngan " + compartments[activeIdx].backendCode + " da khoa");
    printLine(2, "Da luu log NVS");
    printLine(3, "Cho dong bo mang...");
    updateStatusLEDs();
    delay(2000);
    activeOfflineMode = false;
    currentState = STATE_IDLE;
    currentMode = MODE_NONE;
    activeIdx = -1;
    showIdleScreen();
    updateStatusLEDs();
    return;
  }

  printLine(3, "Dang dong bo Server...");
  JsonDocument reqDoc;
  reqDoc["sensorItemDetected"] = sensorDetected;
  reqDoc["weightKg"] = roundf(weightKg * 100.0f) / 100.0f;
  reqDoc["weightStable"] = weightStable;
  if (currentMode == MODE_PICKUP) {
    reqDoc["initialWeightKg"] = roundf(activeInitialWeightKg * 100.0f) / 100.0f;
  }
  String payload;
  serializeJson(reqDoc, payload);

  int code = 0;
  String body;
  String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/sessions/" + activeSessionToken + "/confirm";
  httpRequest("POST", path, payload, code, body);

  if (code == 200) {
    lockCompartment(activeIdx);
    compartments[activeIdx].occupied = (currentMode == MODE_DEPOSIT || currentMode == MODE_RETURN);
    compartments[activeIdx].lastKnownWeightKg = compartments[activeIdx].occupied ? weightKg : 0.0f;
    beepSuccess();

    if (currentMode == MODE_DEPOSIT) printLine(0, "GUI DO THANH CONG!");
    else if (currentMode == MODE_RETURN) printLine(0, "TRA DO THANH CONG!");
    else printLine(0, "NHAN DO THANH CONG!");

    printLine(1, "Ngan " + compartments[activeIdx].backendCode + " da khoa");
    printLine(2, activeOrderNumber.length() > 0 ? activeOrderNumber : "Da cap nhat Webapp");
    printLine(3, "Hoan tat!");

    updateStatusLEDs();
    delay(2000);
    activeSessionToken = "";
    currentState = STATE_IDLE;
    currentMode = MODE_NONE;
    activeIdx = -1;
    syncCompartmentsFromServer();
    showIdleScreen();
    updateStatusLEDs();
  } else {
    beepError();
    String err = extractErrorMessage(body, "Loi xac nhan Server");
    printLine(3, err.substring(0, 20));
    doorWasOpened = false;
    delay(1500);
  }
}

void handleDoorOpenState(char key) {
  if (key == '*') {
    abortSession("Da huy phien!");
    return;
  }

  unsigned long now = millis();
  unsigned long elapsed = now - sessionStartTime;
  if (!doorAjarReported && elapsed >= DOOR_AJAR_WARN_MS && isDoorOpen(activeIdx)) {
    doorAjarReported = true;
    publishOrQueueEvent("DOOR_AJAR", activeIdx, "", readWeightKg(activeIdx));
  }
  if (elapsed >= SESSION_TIMEOUT_MS) {
    abortSession("Het gio (60s)!");
    return;
  }

  if (now - lastSensorRead < 350) return;
  lastSensorRead = now;

  bool doorOpen = isDoorOpen(activeIdx);
  if (doorOpen) doorWasOpened = true;

  float weightKg = readWeightKg(activeIdx);
  int remainSec = (SESSION_TIMEOUT_MS - elapsed) / 1000;

  printLine(0, "NGAN " + compartments[activeIdx].backendCode + " MO (" + String(remainSec) + "s)");
  printLine(1, String("Cua: ") + (doorOpen ? "DANG MO" : "DA DONG"));
  char wBuf[21];
  snprintf(wBuf, sizeof(wBuf), "Can nang: %.2f kg", weightKg);
  printLine(2, String(wBuf));

  if (!doorWasOpened) {
    printLine(3, "Hay gat cong tac MO");
    return;
  }

  if (doorWasOpened && !doorOpen) {
    printLine(3, "Dang on dinh can...");
    bool isStable = false;
    float settledWeight = readStableWeightKg(activeIdx, isStable);
    bool settledHasWeight = (settledWeight >= WEIGHT_THRESHOLD_KG);

    if (currentMode == MODE_DEPOSIT || currentMode == MODE_RETURN) {
      if (settledHasWeight) {
        confirmWithBackend(true, settledWeight, isStable);
      } else {
        beepError();
        printLine(3, "LOI: Can = 0.00 kg!");
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(180); }
        errorLedIdx = -1;
        doorWasOpened = false;
      }
    } else if (currentMode == MODE_PICKUP) {
      if (!settledHasWeight) {
        confirmWithBackend(false, settledWeight, isStable);
      } else {
        beepError();
        printLine(3, "LOI: Hay lay het do!");
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(180); }
        errorLedIdx = -1;
        doorWasOpened = false;
      }
    }
  } else {
    printLine(3, "Dong cua hoac [*] Huy");
  }
}

void monitorIdleTamper() {
  unsigned long now = millis();
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (!compartments[i].occupied) continue;
    if (now - compartments[i].lastTamperAlertMs < 15000) continue;

    if (isDoorOpen(i)) {
      compartments[i].lastTamperAlertMs = now;
      float w = readWeightKg(i);
      Serial.printf("[TAMPER] Cua ngan %s bi mo trai phep!\n", compartments[i].backendCode.c_str());
      publishOrQueueEvent("TAMPER_DOOR_OPEN", i, "", w);
      errorLedIdx = i;
      beepTamperAlarm();
      errorLedIdx = -1;
      continue;
    }

    float currentW = readWeightKg(i);
    if (compartments[i].lastKnownWeightKg >= WEIGHT_THRESHOLD_KG
        && (compartments[i].lastKnownWeightKg - currentW) >= WEIGHT_TAMPER_DROP_KG) {
      compartments[i].lastTamperAlertMs = now;
      Serial.printf("[TAMPER] Sut can ngan %s: %.2f -> %.2f kg\n",
                    compartments[i].backendCode.c_str(), compartments[i].lastKnownWeightKg, currentW);
      publishOrQueueEvent("TAMPER_WEIGHT_DROP", i, "", currentW, compartments[i].lastKnownWeightKg);
      compartments[i].lastKnownWeightKg = currentW;
      errorLedIdx = i;
      beepTamperAlarm();
      errorLedIdx = -1;
    }
  }
}

// ===================== SETUP & LOOP =====================
void connectWiFi() {
  printLine(0, "Ket noi WiFi...");
  printLine(1, WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    printLine(2, "WiFi OK: " + WiFi.localIP().toString());
    configTime(7 * 3600, 0, "pool.ntp.org", "time.nist.gov");
    Serial.println("[WIFI] Connected! IP=" + WiFi.localIP().toString());
  } else {
    printLine(2, "WiFi that bai!");
    Serial.println("[WIFI] Connect timeout!");
  }
  delay(800);
}

void setup() {
  Serial.begin(115200);
  randomSeed(analogRead(0));

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(HC595_DS_PIN, OUTPUT);
  pinMode(HC595_SHCP_PIN, OUTPUT);
  pinMode(HC595_STCP_PIN, OUTPUT);

  pinMode(HC165_PL_PIN, OUTPUT);
  pinMode(HC165_CP_PIN, OUTPUT);
  pinMode(HC165_Q7_PIN, INPUT);
  digitalWrite(HC165_PL_PIN, HIGH);
  digitalWrite(HC165_CP_PIN, LOW);

  for (int c = 0; c < COLS; c++) {
    pinMode(colPins[c], INPUT_PULLUP);
  }

  lcd.init();
  lcd.backlight();
  printLine(0, "Khoi dong 5 ngan...");

  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    compartments[i].servo.attach(compartments[i].servoPin);
    lockCompartment(i);

    compartments[i].scale.begin(compartments[i].dtPin, SHARED_SCK_PIN);
    compartments[i].scale.set_scale(HX711_CAL_FACTOR);
    if (compartments[i].scale.wait_ready_timeout(300)) {
      compartments[i].scale.tare();
    }
  }

  connectWiFi();
  ensureMqttConnected();
  syncCompartmentsFromServer();

  Serial.println("=== CampusHub Smart Locker v4 (MQTT TLS + Offline TOTP + HX711 Tamper) ===");
  showIdleScreen();
  updateStatusLEDs();
}

void loop() {
  unsigned long now = millis();
  if (now - lastLedBlink >= 300) {
    lastLedBlink = now;
    blinkState = !blinkState;
    updateStatusLEDs();
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (mqttClient.connected()) {
      mqttClient.loop();
    } else if (now - lastMqttReconnect >= MQTT_RECONNECT_INTERVAL_MS) {
      lastMqttReconnect = now;
      ensureMqttConnected();
    }
  }

  if (currentState == STATE_INPUT_ORDER && Serial.available()) {
    String serialOrder = Serial.readStringUntil('\n');
    serialOrder.trim();
    if (serialOrder.length() > 0) {
      handleVerifyDepositOrder(serialOrder);
      return;
    }
  }

  if (currentState == STATE_IDLE) {
    if (now - lastTamperCheck >= TAMPER_CHECK_INTERVAL_MS) {
      lastTamperCheck = now;
      monitorIdleTamper();
    }
    if (WiFi.status() == WL_CONNECTED) {
      if (mqttClient.connected() && now - lastTelemetryPublish >= TELEMETRY_INTERVAL_MS) {
        lastTelemetryPublish = now;
        publishTelemetrySnapshot();
      }
      if (!mqttClient.connected() && now - lastDevicePoll >= DEVICE_POLL_INTERVAL_MS) {
        lastDevicePoll = now;
        pollWebappCommand();
        if (currentState != STATE_IDLE) return;
      }
      if (now - lastCompartmentSync >= COMPARTMENT_SYNC_INTERVAL_MS) {
        lastCompartmentSync = now;
        syncCompartmentsFromServer();
      }
    }
  }

  char key = scanKeypad();

  if (currentState == STATE_IDLE) {
    if (key == '#') {
      beep(1000, 60);
      currentState = STATE_INPUT_OFFLINE_OTP;
      inputBuffer = "";
      showOfflineOtpScreen();
    } else if (key == 'A') {
      beep(1000, 60);
      currentMode = MODE_DEPOSIT;
      currentState = (WiFi.status() == WL_CONNECTED) ? STATE_INPUT_ORDER : STATE_INPUT_OFFLINE_OTP;
      inputBuffer = "";
      if (currentState == STATE_INPUT_OFFLINE_OTP) showOfflineOtpScreen(); else showOrderInputScreen();
    } else if (key == 'B') {
      beep(1000, 60);
      currentMode = MODE_PICKUP;
      currentState = (WiFi.status() == WL_CONNECTED) ? STATE_INPUT_PIN : STATE_INPUT_OFFLINE_OTP;
      inputBuffer = "";
      if (currentState == STATE_INPUT_OFFLINE_OTP) showOfflineOtpScreen(); else showPinInputScreen();
    } else if (key == 'C') {
      beep(1000, 60);
      currentMode = MODE_RETURN;
      currentState = (WiFi.status() == WL_CONNECTED) ? STATE_INPUT_ORDER : STATE_INPUT_OFFLINE_OTP;
      inputBuffer = "";
      if (currentState == STATE_INPUT_OFFLINE_OTP) showOfflineOtpScreen(); else showOrderInputScreen();
    } else if (key == 'D') {
      showDiagnosticScreen();
    }
  } else if (currentState == STATE_INPUT_ORDER) {
    if (key != 0) {
      beep(1200, 40);
      if (key == '*') {
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        showIdleScreen();
      } else if (key == '#') {
        handleVerifyDepositOrder(inputBuffer);
      } else if (key >= '0' && key <= '9' && inputBuffer.length() < 13) {
        inputBuffer += key;
        showOrderInputScreen();
      }
    }
  } else if (currentState == STATE_INPUT_PIN) {
    if (key != 0) {
      beep(1200, 40);
      if (key == '*') {
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        showIdleScreen();
      } else if (key == '#') {
        handleVerifyPin();
      } else if (key >= '0' && key <= '9' && inputBuffer.length() < 6) {
        inputBuffer += key;
        showPinInputScreen();
      }
    }
  } else if (currentState == STATE_INPUT_OFFLINE_OTP) {
    if (key != 0) {
      beep(1200, 40);
      if (key == '*') {
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        showIdleScreen();
      } else if (key == '#') {
        handleVerifyOfflineOtp();
      } else if (key >= '0' && key <= '9' && inputBuffer.length() < 8) {
        inputBuffer += key;
        showOfflineOtpScreen();
      }
    }
  } else if (currentState == STATE_DOOR_OPEN) {
    handleDoorOpenState(key);
  }
}
