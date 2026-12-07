#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <HX711.h>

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
  bool occupied;
  String pickupPin;
  int servoPin;
  int dtPin;
  Servo servo;
  HX711 scale;
};

Compartment compartments[NUM_COMPARTMENTS] = {
  {1, false, "",     18, 34, Servo(), HX711()}, // Ngan 1: TRONG
  {2, true,  "2222", 19, 35, Servo(), HX711()}, // Ngan 2: CO DO (PIN 2222)
  {3, false, "",     17, 36, Servo(), HX711()}, // Ngan 3: TRONG (VP = GPIO 36)
  {4, true,  "4444", 4,  39, Servo(), HX711()}, // Ngan 4: CO DO (PIN 4444, VN = GPIO 39)
  {5, false, "",     16, 13, Servo(), HX711()}  // Ngan 5: TRONG
};

// ===================== TRANG THAI HE THONG =====================
enum SystemState {
  STATE_IDLE,
  STATE_CHOOSE_SLOT,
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
unsigned long lastSensorRead = 0;
unsigned long lastLedBlink = 0;
bool blinkState = false;
int errorLedIdx = -1;

// Bien chong doi phim Keypad
char lastRawKey = 0;
unsigned long lastKeyDebounce = 0;
bool keyReported = false;

// ===================== BUS 74HC595 (10 LED + KEYPAD ROWS) =====================
void buildLedBytes(byte& led1to4, byte& led5) {
  led1to4 = 0;
  led5 = 0;
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    bool gOn = false;
    bool rOn = false;
    if (errorLedIdx == i) {
      rOn = blinkState;
    } else if (currentState == STATE_DOOR_OPEN && activeIdx == i) {
      gOn = blinkState;
    } else if (compartments[i].occupied) {
      rOn = true;
    } else {
      gOn = true;
    }

    if (i < 4) {
      if (gOn) led1to4 |= (1 << (i * 2));
      if (rOn) led1to4 |= (1 << (i * 2 + 1));
    } else {
      if (gOn) led5 |= (1 << 0);
      if (rOn) led5 |= (1 << 1);
    }
  }
}

void pushShiftBus(byte ctrlByte, byte ledByte) {
  digitalWrite(HC595_STCP_PIN, LOW);
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, ctrlByte);
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, ledByte);
  digitalWrite(HC595_STCP_PIN, HIGH);
}

void updateStatusLEDs() {
  byte led1to4 = 0, led5 = 0;
  buildLedBytes(led1to4, led5);
  // Giu 4 hang Keypad o muc HIGH (bits 2..5 = 0x3C) khi khong quet
  pushShiftBus((led5 & 0x03) | 0x3C, led1to4);
}

// Quet Keypad 4x4 qua sr_ctrl (Q2..Q5)
char scanKeypad() {
  byte led1to4 = 0, led5 = 0;
  buildLedBytes(led1to4, led5);

  char rawKey = 0;
  for (int r = 0; r < ROWS && rawKey == 0; r++) {
    byte rowMask = (~(1 << (2 + r))) & 0x3C;
    pushShiftBus((led5 & 0x03) | rowMask, led1to4);
    delayMicroseconds(40);
    for (int c = 0; c < COLS; c++) {
      if (digitalRead(colPins[c]) == LOW) {
        rawKey = keys[r][c];
        break;
      }
    }
  }
  pushShiftBus((led5 & 0x03) | 0x3C, led1to4);

  unsigned long now = millis();
  if (rawKey != lastRawKey) {
    lastRawKey = rawKey;
    lastKeyDebounce = now;
    keyReported = false;
  } else if (rawKey != 0 && !keyReported && (now - lastKeyDebounce >= 25)) {
    keyReported = true;
    return rawKey;
  }
  return 0;
}

// ===================== DOC CONG TAC CUA (74HC165) & CAN (HX711) =====================
bool isDoorOpen(int idx) {
  digitalWrite(HC165_PL_PIN, LOW);
  delayMicroseconds(5);
  digitalWrite(HC165_PL_PIN, HIGH);
  byte switches = shiftIn(HC165_Q7_PIN, HC165_CP_PIN, MSBFIRST);
  return (switches & (1 << idx)) != 0;
}

float readWeightKg(int idx) {
  if (!compartments[idx].scale.wait_ready_timeout(250)) {
    return 0.0;
  }
  float kg = compartments[idx].scale.get_units(1);
  return (kg < 0.0) ? 0.0 : kg;
}

// ===================== TIEN ICH AM THANH & LCD =====================
void beep(int freq, int durationMs) {
  tone(BUZZER_PIN, freq, durationMs);
  delay(durationMs + 20);
  noTone(BUZZER_PIN);
}

void beepSuccess() {
  beep(1200, 80);
  beep(1600, 120);
}

void beepError() {
  beep(400, 160);
  beep(300, 200);
}

void printLine(int row, const String& text) {
  lcd.setCursor(0, row);
  String padded = text;
  while (padded.length() < 20) padded += " ";
  lcd.print(padded.substring(0, 20));
}

void lockCompartment(int idx) {
  compartments[idx].servo.write(0);
}

void unlockCompartment(int idx) {
  compartments[idx].servo.write(90);
}

int findFirstEmptyCompartment() {
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (!compartments[i].occupied) return i;
  }
  return -1;
}

// ===================== HIEN THI MAN HINH =====================
void showIdleScreen() {
  printLine(0, "CAMPUSHUB LOCKER v3");
  String row1 = "";
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    row1 += String(i + 1) + (compartments[i].occupied ? ":X " : ":O ");
  }
  printLine(1, row1); // VD: "1:O 2:X 3:O 4:X 5:O" (19 ky tu)
  printLine(2, "[A]Gui [B]Nhan [C]Tra");
  printLine(3, "[D] Kiem tra 5 ngan");
}

void showChooseSlotScreen() {
  String title = (currentMode == MODE_RETURN) ? "TRA DO: CHON NGAN" : "GUI DO: CHON NGAN";
  printLine(0, title);
  String row1 = "";
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    row1 += String(i + 1) + (compartments[i].occupied ? ":X " : ":O ");
  }
  printLine(1, row1);
  printLine(2, "Bam [1-5] hoac [0]Tu");
  printLine(3, "[*] Huy");
}

void showPinInputScreen() {
  printLine(0, "NHAN DO: NHAP PIN");
  printLine(1, "Nhap PIN 4 so + [#]");
  printLine(2, "> " + inputBuffer);
  printLine(3, "[*] Huy   [#] OK");
}

// ===================== CHUC NANG D: CHAN DOAN 5 NGAN =====================
void showDiagnosticScreen() {
  beep(1400, 60);
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    float w = readWeightKg(i);
    bool open = isDoorOpen(i);
    printLine(0, "KIEM TRA NGAN " + String(i + 1) + "/5");
    printLine(1, String("Trang thai: ") + (compartments[i].occupied ? "CO DO" : "TRONG"));
    char buf[21];
    snprintf(buf, sizeof(buf), "Can nang: %.2f kg", w);
    printLine(2, String(buf));
    printLine(3, String("Cua: ") + (open ? "DANG MO" : "DA DONG"));
    Serial.printf("[DIAG Ngan %d] Occupied=%d Door=%s W=%.2fkg\n",
                  i + 1, compartments[i].occupied, open ? "OPEN" : "CLOSED", w);
    delay(1500);
  }
  showIdleScreen();
}

// ===================== PHA 1: MO NGAN TU =====================
void openSlotSession(int idx) {
  activeIdx = idx;
  doorWasOpened = isDoorOpen(activeIdx);
  sessionStartTime = millis();
  unlockCompartment(activeIdx);
  beepSuccess();
  currentState = STATE_DOOR_OPEN;
  updateStatusLEDs();
  Serial.printf("[PHA 1] Mo Ngan %d (Mode=%d)\n", compartments[activeIdx].id, currentMode);
}

void handleChooseSlotKey(char key) {
  int idx = -1;
  if (key == '0' || key == '#') {
    idx = findFirstEmptyCompartment();
    if (idx == -1) {
      beepError();
      printLine(2, "Tat ca 5 ngan da day");
      delay(1400);
      currentState = STATE_IDLE;
      currentMode = MODE_NONE;
      showIdleScreen();
      return;
    }
  } else if (key >= '1' && key <= '5') {
    idx = key - '1';
    if (compartments[idx].occupied) {
      beepError();
      printLine(2, "Ngan " + String(idx + 1) + " da co do!");
      delay(1200);
      showChooseSlotScreen();
      return;
    }
  } else {
    return;
  }
  openSlotSession(idx);
}

void handleVerifyPin() {
  if (inputBuffer.length() != 4) {
    beepError();
    printLine(3, "Can du 4 chu so!");
    delay(1100);
    showPinInputScreen();
    return;
  }

  int foundIdx = -1;
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (compartments[i].occupied && inputBuffer == compartments[i].pickupPin) {
      foundIdx = i;
      break;
    }
  }

  if (foundIdx == -1) {
    beepError();
    printLine(2, "Sai ma PIN!");
    printLine(3, "Thu lai hoac bam [*]");
    inputBuffer = "";
    delay(1200);
    showPinInputScreen();
    return;
  }

  openSlotSession(foundIdx);
}

// ===================== PHA 2: CAM BIEN CAN & DONG CUA =====================
void abortSession(const String& reason) {
  lockCompartment(activeIdx);
  beepError();
  printLine(3, reason);
  Serial.printf("[HUY PHIEN] Ngan %d: %s\n", compartments[activeIdx].id, reason.c_str());
  delay(1400);
  currentState = STATE_IDLE;
  currentMode = MODE_NONE;
  activeIdx = -1;
  showIdleScreen();
  updateStatusLEDs();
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

  printLine(0, "NGAN " + String(compartments[activeIdx].id) + " MO (" + String(remainSec) + "s)");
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
        lockCompartment(activeIdx);
        compartments[activeIdx].occupied = true;
        compartments[activeIdx].pickupPin = String(random(1000, 9999));
        beepSuccess();

        printLine(0, currentMode == MODE_RETURN ? "TRA DO THANH CONG!" : "GUI DO THANH CONG!");
        printLine(1, "Ngan " + String(compartments[activeIdx].id) + " da khoa");
        printLine(2, "PIN nhan: " + compartments[activeIdx].pickupPin);
        printLine(3, "Bam phim bat ky...");
        Serial.printf("[PHA 2 OK] Ngan %d da khoa! PIN nhan moi: %s (W=%.2fkg)\n",
                      compartments[activeIdx].id, compartments[activeIdx].pickupPin.c_str(), weightKg);

        updateStatusLEDs();
        while (scanKeypad() == 0) { delay(30); }
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        activeIdx = -1;
        showIdleScreen();
        updateStatusLEDs();
      } else {
        beepError();
        printLine(3, "LOI: Can = 0.00 kg!");
        Serial.printf("[PHA 2 FAIL] Ngan %d chua co hang (W=%.2fkg)\n",
                      compartments[activeIdx].id, weightKg);
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(180); }
        errorLedIdx = -1;
        doorWasOpened = false;
      }
    } else if (currentMode == MODE_PICKUP) {
      if (!hasWeight) {
        lockCompartment(activeIdx);
        compartments[activeIdx].occupied = false;
        compartments[activeIdx].pickupPin = "";
        beepSuccess();

        printLine(0, "NHAN DO THANH CONG!");
        printLine(1, "Ngan " + String(compartments[activeIdx].id) + " da khoa");
        printLine(2, "Cam on ban!");
        printLine(3, "");
        Serial.printf("[PHA 2 OK] Da nhan het do Ngan %d!\n", compartments[activeIdx].id);

        updateStatusLEDs();
        delay(1800);
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        activeIdx = -1;
        showIdleScreen();
        updateStatusLEDs();
      } else {
        beepError();
        printLine(3, "LOI: Hay lay het do!");
        Serial.printf("[PHA 2 FAIL] Ngan %d van con do (W=%.2fkg)\n",
                      compartments[activeIdx].id, weightKg);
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

  Serial.println("=== CampusHub Smart Locker v3 (5 Ngan) ===");
  Serial.println("Gui do [A] / Tra do [C]: Bam [1-5] hoac [0] tu chon ngan");
  Serial.println("Nhan do [B]: PIN mac dinh Ngan 2 = 2222 | Ngan 4 = 4444");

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

  char key = scanKeypad();

  if (currentState == STATE_IDLE) {
    if (key == 'A') {
      beep(1000, 60);
      currentMode = MODE_DEPOSIT;
      currentState = STATE_CHOOSE_SLOT;
      showChooseSlotScreen();
    } else if (key == 'B') {
      beep(1000, 60);
      currentMode = MODE_PICKUP;
      currentState = STATE_INPUT_PIN;
      inputBuffer = "";
      showPinInputScreen();
    } else if (key == 'C') {
      beep(1000, 60);
      currentMode = MODE_RETURN;
      currentState = STATE_CHOOSE_SLOT;
      showChooseSlotScreen();
    } else if (key == 'D') {
      showDiagnosticScreen();
    }
  } else if (currentState == STATE_CHOOSE_SLOT) {
    if (key != 0) {
      beep(1200, 40);
      if (key == '*') {
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        showIdleScreen();
      } else {
        handleChooseSlotKey(key);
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
      } else if (key >= '0' && key <= '9' && inputBuffer.length() < 4) {
        inputBuffer += key;
        showPinInputScreen();
      }
    }
  } else if (currentState == STATE_DOOR_OPEN) {
    handleDoorOpenState(key);
  }
}
