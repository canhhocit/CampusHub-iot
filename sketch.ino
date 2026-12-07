#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>
#include <ESP32Servo.h>
#include <HX711.h>

// ===================== CAU HINH PHAN CUNG v2 (4 NGAN) =====================
#define BUZZER_PIN       15
#define SHARED_TRIG_PIN  16
#define SHARED_SCK_PIN   5
#define MUX_COM_PIN      34  // Doc chung 4 Switch + 4 ECHO + 4 HX711 DT qua CD74HC4067

// Chuoi 2 IC 74HC595: sr_led (8 LED) -> sr_mux (S0..S3 cua CD74HC4067)
#define HC595_DS_PIN     2
#define HC595_SHCP_PIN   12
#define HC595_STCP_PIN   0

// Nguong cam bien & Timeout Pha 1
const float WEIGHT_THRESHOLD_KG = 0.05;
const float DIST_THRESHOLD_CM   = 20.0;
const float HX711_CAL_FACTOR    = 420.0;
const unsigned long SESSION_TIMEOUT_MS = 60000; // Tu dong huy sau 60s neu chua dong cua

// Keypad 4x4
const byte ROWS = 4;
const byte COLS = 4;
char keys[ROWS][COLS] = {
  {'1', '2', '3', 'A'},
  {'4', '5', '6', 'B'},
  {'7', '8', '9', 'C'},
  {'*', '0', '#', 'D'}
};
byte rowPins[ROWS] = {13, 14, 27, 26};
byte colPins[COLS] = {25, 33, 32, 23};

Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);
LiquidCrystal_I2C lcd(0x27, 20, 4);

// ===================== CAU TRUC 4 NGAN TU =====================
const int NUM_COMPARTMENTS = 4;

struct Compartment {
  int id;
  bool occupied;
  String pickupPin;
  int servoPin;
  Servo servo;
  HX711 scale;
};

Compartment compartments[NUM_COMPARTMENTS] = {
  {1, false, "",       18, Servo(), HX711()}, // Ngan 1: TRONG
  {2, true,  "654321", 19, Servo(), HX711()}, // Ngan 2: CO DO (PIN 654321)
  {3, false, "",       17, Servo(), HX711()}, // Ngan 3: TRONG
  {4, true,  "888888", 4,  Servo(), HX711()}  // Ngan 4: CO DO (PIN 888888)
};

// Danh sach ma don hop le cho Gui do [A] va Tra do thue [C] (he thong tu chon ngan trong)
const char* VALID_DEPOSIT_CODES[] = {"111111", "222222", "333333", "444444"};
const char* VALID_RETURN_CODES[]  = {"555555", "777777"};

// ===================== TRANG THAI HE THONG =====================
enum SystemState {
  STATE_IDLE,
  STATE_INPUT_CODE,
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
byte currentMuxChannel = 0;

// ===================== BUS 74HC595 + CD74HC4067 =====================
byte buildLedMask() {
  byte mask = 0;
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    int greenBit = i * 2;
    int redBit = i * 2 + 1;

    if (errorLedIdx == i) {
      if (blinkState) mask |= (1 << redBit);
    } else if (currentState == STATE_DOOR_OPEN && activeIdx == i) {
      if (blinkState) mask |= (1 << greenBit);
    } else if (compartments[i].occupied) {
      mask |= (1 << redBit);
    } else {
      mask |= (1 << greenBit);
    }
  }
  return mask;
}

void pushBus(byte muxCh, byte ledMask) {
  digitalWrite(HC595_STCP_PIN, LOW);
  // Byte day vao truoc se chay sang IC thu 2 (sr_mux)
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, muxCh & 0x0F);
  // Byte day vao sau nam o IC dau tien (sr_led)
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, ledMask);
  digitalWrite(HC595_STCP_PIN, HIGH);
}

void selectMuxChannel(byte ch) {
  currentMuxChannel = ch;
  pushBus(currentMuxChannel, buildLedMask());
  delayMicroseconds(50);
}

void updateStatusLEDs() {
  pushBus(currentMuxChannel, buildLedMask());
}

// ===================== TIEN ICH AM THANH & LCD =====================
void beep(int freq, int durationMs) {
  tone(BUZZER_PIN, freq, durationMs);
  delay(durationMs + 20);
  noTone(BUZZER_PIN);
}

void beepSuccess() {
  beep(1200, 90);
  beep(1600, 140);
}

void beepError() {
  beep(400, 180);
  beep(300, 220);
}

void printLine(int row, const String& text) {
  lcd.setCursor(0, row);
  String padded = text;
  while (padded.length() < 20) padded += " ";
  lcd.print(padded.substring(0, 20));
}

// ===================== DOC CAM BIEN QUA MUX =====================
// Kenh 0..3: Switch | Kenh 4..7: HC-SR04 ECHO | Kenh 8..11: HX711 DT
bool isDoorOpen(int idx) {
  selectMuxChannel(idx);
  return digitalRead(MUX_COM_PIN) == HIGH;
}

float readDistanceCm(int idx) {
  selectMuxChannel(4 + idx);
  digitalWrite(SHARED_TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(SHARED_TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(SHARED_TRIG_PIN, LOW);

  long duration = pulseIn(MUX_COM_PIN, HIGH, 30000);
  if (duration == 0) return 400.0;
  return duration / 58.0;
}

float readWeightKg(int idx) {
  selectMuxChannel(8 + idx);
  if (!compartments[idx].scale.is_ready()) return 0.0;
  float kg = compartments[idx].scale.get_units(2);
  return (kg < 0) ? 0.0 : kg;
}

// ===================== HIEN THI MAN HINH =====================
void showIdleScreen() {
  printLine(0, "CAMPUSHUB LOCKER v2");
  String row1 = "";
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    row1 += String(i + 1) + (compartments[i].occupied ? ":DO " : ":OK ");
  }
  printLine(1, row1);
  printLine(2, "[A]Gui [B]Nhan [C]Tra");
  printLine(3, "[D] Kiem tra 4 ngan");
}

void showInputScreen() {
  String title = "CHE DO: GUI DO";
  if (currentMode == MODE_PICKUP) title = "CHE DO: NHAN DO";
  if (currentMode == MODE_RETURN) title = "CHE DO: TRA DO THUE";
  printLine(0, title);
  printLine(1, "Nhap ma 6 so + [#]:");
  printLine(2, "> " + inputBuffer);
  printLine(3, "[*] Huy   [#] OK");
}

void lockCompartment(int idx) {
  compartments[idx].servo.write(0);
}

void unlockCompartment(int idx) {
  compartments[idx].servo.write(90);
}

bool isCodeInList(const String& code, const char* list[], int count) {
  for (int i = 0; i < count; i++) {
    if (code == list[i]) return true;
  }
  return false;
}

int findFirstEmptyCompartment() {
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    if (!compartments[i].occupied) return i;
  }
  return -1;
}

// ===================== CHUC NANG D: CHAN DOAN 4 NGAN =====================
void showDiagnosticScreen() {
  beep(1400, 60);
  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    float w = readWeightKg(i);
    float d = readDistanceCm(i);
    bool open = isDoorOpen(i);
    printLine(0, "KIEM TRA NGAN " + String(i + 1) + "/4");
    printLine(1, String("Trang thai: ") + (compartments[i].occupied ? "CO DO" : "TRONG"));
    char buf[21];
    snprintf(buf, sizeof(buf), "W:%.2fkg KC:%.0fcm", w, d);
    printLine(2, String(buf));
    printLine(3, String("Cua: ") + (open ? "MO" : "DONG") + " (Cho 2s)");
    Serial.printf("[DIAG Ngan %d] Occupied=%d Door=%s W=%.2fkg D=%.1fcm\n",
                  i + 1, compartments[i].occupied, open ? "OPEN" : "CLOSED", w, d);
    delay(1500);
  }
  showIdleScreen();
}

// ===================== XU LY PHA 1: XAC THUC & TU PHAN BO =====================
void handleVerifyCode() {
  if (inputBuffer.length() != 6) {
    beepError();
    printLine(3, "Can du 6 chu so!");
    delay(1200);
    showInputScreen();
    return;
  }

  int foundIdx = -1;
  if (currentMode == MODE_DEPOSIT) {
    if (isCodeInList(inputBuffer, VALID_DEPOSIT_CODES, 4)) {
      foundIdx = findFirstEmptyCompartment();
      if (foundIdx == -1) {
        beepError();
        printLine(2, "Tu da day het ngan!");
        delay(1500);
        currentState = STATE_IDLE;
        showIdleScreen();
        return;
      }
    }
  } else if (currentMode == MODE_RETURN) {
    if (isCodeInList(inputBuffer, VALID_RETURN_CODES, 2)) {
      foundIdx = findFirstEmptyCompartment();
      if (foundIdx == -1) {
        beepError();
        printLine(2, "Tu da day het ngan!");
        delay(1500);
        currentState = STATE_IDLE;
        showIdleScreen();
        return;
      }
    }
  } else if (currentMode == MODE_PICKUP) {
    for (int i = 0; i < NUM_COMPARTMENTS; i++) {
      if (compartments[i].occupied && inputBuffer == compartments[i].pickupPin) {
        foundIdx = i;
        break;
      }
    }
  }

  if (foundIdx == -1) {
    beepError();
    printLine(2, "Ma khong hop le!");
    printLine(3, "Thu lai hoac bam [*]");
    inputBuffer = "";
    delay(1400);
    showInputScreen();
    return;
  }

  activeIdx = foundIdx;
  doorWasOpened = isDoorOpen(activeIdx);
  sessionStartTime = millis();
  unlockCompartment(activeIdx);
  beepSuccess();
  currentState = STATE_DOOR_OPEN;
  updateStatusLEDs();
  Serial.printf("[PHA 1] Tu cap Ngan %d (Mode=%d)\n", compartments[activeIdx].id, currentMode);
}

// ===================== XU LY PHA 2: CAM BIEN & DONG CUA =====================
void abortSession(const String& reason) {
  lockCompartment(activeIdx);
  beepError();
  printLine(3, reason);
  Serial.printf("[HUY PHIEN] Ngan %d: %s\n", compartments[activeIdx].id, reason.c_str());
  delay(1500);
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
  float distCm = readDistanceCm(activeIdx);
  bool hasWeight = (weightKg >= WEIGHT_THRESHOLD_KG);
  bool hasDist = (distCm <= DIST_THRESHOLD_CM);
  int remainSec = (SESSION_TIMEOUT_MS - elapsed) / 1000;

  printLine(0, "NGAN " + String(compartments[activeIdx].id) + " MO (" + String(remainSec) + "s)");
  printLine(1, String("Cua: ") + (doorOpen ? "DANG MO" : "DA DONG"));
  char sensorBuf[21];
  snprintf(sensorBuf, sizeof(sensorBuf), "W:%.2fkg KC:%.0fcm", weightKg, distCm);
  printLine(2, String(sensorBuf));

  if (!doorWasOpened) {
    printLine(3, "Hay mo cua ngan tu!");
    return;
  }

  if (doorWasOpened && !doorOpen) {
    if (currentMode == MODE_DEPOSIT || currentMode == MODE_RETURN) {
      if (hasWeight && hasDist) {
        lockCompartment(activeIdx);
        compartments[activeIdx].occupied = true;
        compartments[activeIdx].pickupPin = String(random(100000, 999999));
        beepSuccess();

        printLine(0, currentMode == MODE_RETURN ? "TRA DO THANH CONG!" : "GUI DO THANH CONG!");
        printLine(1, "Ngan " + String(compartments[activeIdx].id) + " da khoa");
        printLine(2, "PIN nhan: " + compartments[activeIdx].pickupPin);
        printLine(3, "Bam phim bat ky...");
        Serial.printf("[PHA 2 OK] Ngan %d da khoa! PIN moi: %s\n",
                      compartments[activeIdx].id, compartments[activeIdx].pickupPin.c_str());

        updateStatusLEDs();
        while (keypad.getKey() == NO_KEY) { delay(50); }
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        activeIdx = -1;
        showIdleScreen();
        updateStatusLEDs();
      } else {
        beepError();
        if (!hasWeight && !hasDist) printLine(3, "LOI: Ngan dang trong!");
        else if (!hasWeight) printLine(3, "LOI: Can = 0kg!");
        else printLine(3, "LOI: Sieu am > 20cm!");
        Serial.printf("[PHA 2 FAIL] Ngan %d (W=%.2fkg, D=%.1fcm)\n",
                      compartments[activeIdx].id, weightKg, distCm);
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(180); }
        errorLedIdx = -1;
        doorWasOpened = false;
      }
    } else if (currentMode == MODE_PICKUP) {
      if (!hasWeight && !hasDist) {
        lockCompartment(activeIdx);
        compartments[activeIdx].occupied = false;
        compartments[activeIdx].pickupPin = "";
        beepSuccess();

        printLine(0, "NHAN DO THANH CONG!");
        printLine(1, "Ngan " + String(compartments[activeIdx].id) + " da khoa");
        printLine(2, "Cam on ban!");
        printLine(3, "");
        Serial.printf("[PHA 2 OK] Nhan do Ngan %d xong!\n", compartments[activeIdx].id);

        updateStatusLEDs();
        delay(2000);
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        activeIdx = -1;
        showIdleScreen();
        updateStatusLEDs();
      } else {
        beepError();
        printLine(3, "LOI: Hay lay het do!");
        Serial.printf("[PHA 2 FAIL] Con vat Ngan %d (W=%.2fkg, D=%.1fcm)\n",
                      compartments[activeIdx].id, weightKg, distCm);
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
  pinMode(SHARED_TRIG_PIN, OUTPUT);
  digitalWrite(SHARED_TRIG_PIN, LOW);
  pinMode(MUX_COM_PIN, INPUT);

  pinMode(HC595_DS_PIN, OUTPUT);
  pinMode(HC595_SHCP_PIN, OUTPUT);
  pinMode(HC595_STCP_PIN, OUTPUT);

  lcd.init();
  lcd.backlight();
  printLine(0, "Khoi dong 4 ngan...");

  for (int i = 0; i < NUM_COMPARTMENTS; i++) {
    compartments[i].servo.attach(compartments[i].servoPin);
    lockCompartment(i);

    selectMuxChannel(8 + i);
    compartments[i].scale.begin(MUX_COM_PIN, SHARED_SCK_PIN);
    compartments[i].scale.set_scale(HX711_CAL_FACTOR);
    compartments[i].scale.tare();
  }

  Serial.println("=== CampusHub Smart Locker v2 (4 Ngan) ===");
  Serial.println("Gui do [A]: 111111 / 222222 / 333333 / 444444");
  Serial.println("Tra do [C]: 555555 / 777777");
  Serial.println("Nhan do [B]: Ngan 2 = 654321 | Ngan 4 = 888888");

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

  char key = keypad.getKey();

  if (currentState == STATE_IDLE) {
    if (key == 'A') {
      beep(1000, 60);
      currentMode = MODE_DEPOSIT;
      currentState = STATE_INPUT_CODE;
      inputBuffer = "";
      showInputScreen();
    } else if (key == 'B') {
      beep(1000, 60);
      currentMode = MODE_PICKUP;
      currentState = STATE_INPUT_CODE;
      inputBuffer = "";
      showInputScreen();
    } else if (key == 'C') {
      beep(1000, 60);
      currentMode = MODE_RETURN;
      currentState = STATE_INPUT_CODE;
      inputBuffer = "";
      showInputScreen();
    } else if (key == 'D') {
      showDiagnosticScreen();
    }
  } else if (currentState == STATE_INPUT_CODE) {
    if (key != NO_KEY) {
      beep(1200, 40);
      if (key == '*') {
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        showIdleScreen();
      } else if (key == '#') {
        handleVerifyCode();
      } else if (key >= '0' && key <= '9' && inputBuffer.length() < 6) {
        inputBuffer += key;
        showInputScreen();
      }
    }
  } else if (currentState == STATE_DOOR_OPEN) {
    handleDoorOpenState(key);
  }
}
