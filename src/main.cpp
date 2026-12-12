#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <HX711.h>

// ===================== CAU HINH KET NOI BACKEND =====================
// - Wokwi VS Code + Backend local: "http://host.wokwi.internal:8080"
// - Wokwi Web / Tunnel / Cloud:    "https://your-backend-domain.com"
const char* WIFI_SSID    = "Wokwi-GUEST";
const char* WIFI_PASS    = "";
const char* API_BASE_URL = "http://host.wokwi.internal:8080";
const long  LOCKER_ID    = 1;

const unsigned long DEVICE_POLL_INTERVAL_MS      = 2000;
const unsigned long COMPARTMENT_SYNC_INTERVAL_MS = 10000;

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

// Nguong cam bien can & Timeout Pha 1
const float WEIGHT_THRESHOLD_KG = 0.05;
const float HX711_CAL_FACTOR    = 420.0;
const unsigned long SESSION_TIMEOUT_MS = 60000; // Tu dong khoa lai sau 60s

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
};

Compartment compartments[NUM_COMPARTMENTS] = {
  {1, 1, "A1", false, 18, 34, Servo(), HX711()},
  {2, 2, "A2", false, 19, 35, Servo(), HX711()},
  {3, 3, "A3", false, 17, 36, Servo(), HX711()},
  {4, 4, "A4", false, 4,  39, Servo(), HX711()},
  {5, 5, "A5", false, 16, 13, Servo(), HX711()}
};

// ===================== TRANG THAI HE THONG =====================
enum SystemState {
  STATE_IDLE,
  STATE_INPUT_ORDER,
  STATE_INPUT_PIN,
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
unsigned long sessionStartTime = 0;

String activeSessionToken = "";
String lastHandledSessionToken = "";
String activeOrderNumber = "";
String activeProductTitle = "";

unsigned long lastLedBlink = 0;
unsigned long lastSensorRead = 0;
unsigned long lastDevicePoll = 0;
unsigned long lastCompartmentSync = 0;
bool blinkState = false;
int errorLedIdx = -1;

byte srLedByte = 0;
byte srCtrlByte = 0x3C;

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
    return (kg < 0.0) ? 0.0 : kg;
  }
  return 0.0;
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
  // Fallback: lay so cuoi trong ma ngan (vd: "A2" -> index 1, "C5" -> index 4)
  for (int k = backendCode.length() - 1; k >= 0; k--) {
    if (isDigit(backendCode[k])) {
      int num = backendCode[k] - '1';
      if (num >= 0 && num < NUM_COMPARTMENTS) return num;
      break;
    }
  }
  return 0;
}

// ===================== HIEN THI MAN HINH =====================
void showIdleScreen() {
  String wifiMark = (WiFi.status() == WL_CONNECTED) ? "ON" : "OFF";
  printLine(0, "CAMPUSHUB LOCKER " + wifiMark);
  String row1 = "";
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    row1 += String(i + 1) + (compartments[i].occupied ? ":X " : ":O ");
  }
  printLine(1, row1);
  printLine(2, "[A]Gui [B]Nhan [C]Tra");
  printLine(3, "[D] Kiem tra 5 ngan");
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
    compartments[i].backendCode = String(obj["code"] | ("A" + String(i + 1)));
    String st = String(obj["status"] | "AVAILABLE");
    compartments[i].occupied = (st == "OCCUPIED" || st == "RESERVED");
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
  sessionStartTime = millis();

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
    Serial.printf("[DIAG Ngan %d/%s] Occupied=%d Door=%s W=%.2fkg\n",
                  i + 1, compartments[i].backendCode.c_str(),
                  compartments[i].occupied, open ? "OPEN" : "CLOSED", w);
    delay(1500);
  }
  showIdleScreen();
}

// ===================== PHA 1: XAC THUC VOI BACKEND =====================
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
    Serial.printf("[PIN FAIL] HTTP %d: %s\n", code, body.c_str());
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
    Serial.printf("[DEPOSIT FAIL] HTTP %d: %s\n", code, body.c_str());
    inputBuffer = "";
    delay(1400);
    showOrderInputScreen();
  }
}

// ===================== PHA 2: CAM BIEN CAN & XAC NHAN BACKEND =====================
void abortSession(const String& reason) {
  lockCompartment(activeIdx);
  beepError();
  printLine(3, reason);

  if (activeSessionToken.length() > 0) {
    int code = 0;
    String body;
    String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/sessions/" + activeSessionToken + "/cancel";
    httpRequest("POST", path, "{}", code, body);
    Serial.printf("[HUY PHIEN] Ngan %d | HTTP %d | %s\n",
                  compartments[activeIdx].id, code, reason.c_str());
  }

  delay(1400);
  activeSessionToken = "";
  currentState = STATE_IDLE;
  currentMode = MODE_NONE;
  activeIdx = -1;
  syncCompartmentsFromServer();
  showIdleScreen();
  updateStatusLEDs();
}

void confirmWithBackend(bool sensorDetected, float weightKg) {
  printLine(3, "Dang dong bo Server...");
  JsonDocument reqDoc;
  reqDoc["sensorItemDetected"] = sensorDetected;
  String payload;
  serializeJson(reqDoc, payload);

  int code = 0;
  String body;
  String path = "/api/v1/kiosk/lockers/" + String(LOCKER_ID) + "/sessions/" + activeSessionToken + "/confirm";
  httpRequest("POST", path, payload, code, body);

  if (code == 200) {
    lockCompartment(activeIdx);
    compartments[activeIdx].occupied = (currentMode == MODE_DEPOSIT || currentMode == MODE_RETURN);
    beepSuccess();

    if (currentMode == MODE_DEPOSIT) printLine(0, "GUI DO THANH CONG!");
    else if (currentMode == MODE_RETURN) printLine(0, "TRA DO THANH CONG!");
    else printLine(0, "NHAN DO THANH CONG!");

    printLine(1, "Ngan " + compartments[activeIdx].backendCode + " da khoa");
    printLine(2, activeOrderNumber.length() > 0 ? activeOrderNumber : "Da cap nhat Webapp");
    printLine(3, "Hoan tat!");
    Serial.printf("[PHA 2 OK] Ngan %s da xac nhan voi Backend (W=%.2fkg)\n",
                  compartments[activeIdx].backendCode.c_str(), weightKg);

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
    Serial.printf("[PHA 2 SERVER ERR] HTTP %d: %s\n", code, body.c_str());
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
  if (elapsed >= SESSION_TIMEOUT_MS) {
    abortSession("Het gio (60s)!");
    return;
  }

  if (now - lastSensorRead < 350) return;
  lastSensorRead = now;

  bool doorOpen = isDoorOpen(activeIdx);
  if (doorOpen) doorWasOpened = true;

  float weightKg = readWeightKg(activeIdx);
  bool hasWeight = (weightKg >= WEIGHT_THRESHOLD_KG);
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
    if (currentMode == MODE_DEPOSIT || currentMode == MODE_RETURN) {
      if (hasWeight) {
        confirmWithBackend(true, weightKg);
      } else {
        beepError();
        printLine(3, "LOI: Can = 0.00 kg!");
        Serial.printf("[PHA 2 FAIL] Ngan %s chua co hang (W=%.2fkg)\n",
                      compartments[activeIdx].backendCode.c_str(), weightKg);
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(180); }
        errorLedIdx = -1;
        doorWasOpened = false;
      }
    } else if (currentMode == MODE_PICKUP) {
      if (!hasWeight) {
        confirmWithBackend(false, weightKg);
      } else {
        beepError();
        printLine(3, "LOI: Hay lay het do!");
        Serial.printf("[PHA 2 FAIL] Ngan %s van con do (W=%.2fkg)\n",
                      compartments[activeIdx].backendCode.c_str(), weightKg);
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
  syncCompartmentsFromServer();

  Serial.println("=== CampusHub Smart Locker v3 (IoT Connected) ===");
  Serial.printf("Backend: %s | Locker ID: %ld\n", API_BASE_URL, LOCKER_ID);
  Serial.println("Tip: Gui/Tra do co the nhap so duoi ma don tren Keypad hoac go full ORD-... qua Serial!");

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

  // Cho phep nhap ma don hang day du (vd: ORD-...) qua Serial Monitor khi dang o STATE_INPUT_ORDER
  if (currentState == STATE_INPUT_ORDER && Serial.available()) {
    String serialOrder = Serial.readStringUntil('\n');
    serialOrder.trim();
    if (serialOrder.length() > 0) {
      handleVerifyDepositOrder(serialOrder);
      return;
    }
  }

  // Polling lenh tu Webapp & dong bo trang thai tu khi dang ranh
  if (currentState == STATE_IDLE && WiFi.status() == WL_CONNECTED) {
    if (now - lastDevicePoll >= DEVICE_POLL_INTERVAL_MS) {
      lastDevicePoll = now;
      pollWebappCommand();
      if (currentState != STATE_IDLE) return;
    }
    if (now - lastCompartmentSync >= COMPARTMENT_SYNC_INTERVAL_MS) {
      lastCompartmentSync = now;
      syncCompartmentsFromServer();
    }
  }

  char key = scanKeypad();

  if (currentState == STATE_IDLE) {
    if (key == 'A') {
      beep(1000, 60);
      currentMode = MODE_DEPOSIT;
      currentState = STATE_INPUT_ORDER;
      inputBuffer = "";
      showOrderInputScreen();
    } else if (key == 'B') {
      beep(1000, 60);
      currentMode = MODE_PICKUP;
      currentState = STATE_INPUT_PIN;
      inputBuffer = "";
      showPinInputScreen();
    } else if (key == 'C') {
      beep(1000, 60);
      currentMode = MODE_RETURN;
      currentState = STATE_INPUT_ORDER;
      inputBuffer = "";
      showOrderInputScreen();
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
  } else if (currentState == STATE_DOOR_OPEN) {
    handleDoorOpenState(key);
  }
}
