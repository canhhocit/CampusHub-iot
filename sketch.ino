#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>
#include <ESP32Servo.h>
#include <HX711.h>

// ===================== CAU HINH PHAN CUNG =====================
#define BUZZER_PIN       15
#define SHARED_TRIG_PIN  16
#define SHARED_SCK_PIN   5

// IC 74HC595 dieu khien 4 LED bao trang thai (2 LED/ngan)
#define HC595_DS_PIN     2
#define HC595_SHCP_PIN   12
#define HC595_STCP_PIN   0

// Nguong cam bien Pha 2 (Kiem tra vat the)
const float WEIGHT_THRESHOLD_KG = 0.05;  // >= 50g coi la co vat nang
const float DIST_THRESHOLD_CM   = 20.0;  // <= 20cm coi la co vat chan sieu am
const float HX711_CAL_FACTOR    = 420.0; // He so chuan cho Load Cell 5kg tren Wokwi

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

// ===================== CAU TRUC NGAN TU =====================
struct Compartment {
  int id;
  bool occupied;
  String depositCode; // Ma don hang 6 so de gui do
  String pickupPin;   // Ma PIN 6 so de nhan do
  int servoPin;
  int switchPin;
  int echoPin;
  int hxDtPin;
  Servo servo;
  HX711 scale;
};

Compartment compartments[2] = {
  // Ngan 1: Ban dau TRONG, san sang gui do voi ma 111111
  {1, false, "111111", "", 18, 34, 35, 17, Servo(), HX711()},
  // Ngan 2: Ban dau CO DO, san sang nhan do voi PIN 654321 (sw2=VN/39, echo2=VP/36)
  {2, true, "222222", "654321", 19, 39, 36, 4, Servo(), HX711()}
};

// ===================== TRANG THAI HE THONG =====================
enum SystemState {
  STATE_IDLE,
  STATE_INPUT_CODE,
  STATE_DOOR_OPEN
};

enum ActionMode {
  MODE_NONE,
  MODE_DEPOSIT,
  MODE_PICKUP
};

SystemState currentState = STATE_IDLE;
ActionMode currentMode = MODE_NONE;
String inputBuffer = "";
int activeIdx = -1;
bool doorWasOpened = false;
unsigned long lastSensorRead = 0;
unsigned long lastLedBlink = 0;
bool blinkState = false;
int errorLedIdx = -1;

// ===================== DIEU KHIEN 4 LED QUA 74HC595 =====================
// Bit 0: Ngan 1 Xanh | Bit 1: Ngan 1 Do | Bit 2: Ngan 2 Xanh | Bit 3: Ngan 2 Do
void writeShiftRegister(byte pattern) {
  digitalWrite(HC595_STCP_PIN, LOW);
  shiftOut(HC595_DS_PIN, HC595_SHCP_PIN, MSBFIRST, pattern);
  digitalWrite(HC595_STCP_PIN, HIGH);
}

void updateStatusLEDs() {
  byte mask = 0;
  for (int i = 0; i < 2; i++) {
    int greenBit = i * 2;
    int redBit = i * 2 + 1;

    if (errorLedIdx == i) {
      // Nhay LED Do khi co loi cam bien
      if (blinkState) mask |= (1 << redBit);
    } else if (currentState == STATE_DOOR_OPEN && activeIdx == i) {
      // Nhay LED Xanh khi ngan dang mo chot cho thao tac
      if (blinkState) mask |= (1 << greenBit);
    } else if (compartments[i].occupied) {
      // Ngan dang CO DO -> Sang LED Do
      mask |= (1 << redBit);
    } else {
      // Ngan dang TRONG -> Sang LED Xanh
      mask |= (1 << greenBit);
    }
  }
  writeShiftRegister(mask);
}

// ===================== TIEN ICH AM THANH & LCD =====================
void beep(int freq, int durationMs) {
  tone(BUZZER_PIN, freq, durationMs);
  delay(durationMs + 20);
  noTone(BUZZER_PIN);
}

void beepSuccess() {
  beep(1200, 100);
  beep(1600, 150);
}

void beepError() {
  beep(400, 200);
  beep(300, 250);
}

void printLine(int row, const String& text) {
  lcd.setCursor(0, row);
  String padded = text;
  while (padded.length() < 20) padded += " ";
  lcd.print(padded.substring(0, 20));
}

// ===================== DOC CAM BIEN =====================
// Switch: LOW = Cua DONG (noi GND), HIGH = Cua MO (noi 3V3)
bool isDoorOpen(int idx) {
  return digitalRead(compartments[idx].switchPin) == HIGH;
}

float readDistanceCm(int idx) {
  digitalWrite(SHARED_TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(SHARED_TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(SHARED_TRIG_PIN, LOW);

  long duration = pulseIn(compartments[idx].echoPin, HIGH, 30000);
  if (duration == 0) return 400.0; // Khong co vat can
  return duration / 58.0;
}

float readWeightKg(int idx) {
  if (!compartments[idx].scale.is_ready()) return 0.0;
  float kg = compartments[idx].scale.get_units(2);
  return (kg < 0) ? 0.0 : kg;
}

// ===================== HIEN THI MAN HINH =====================
void showIdleScreen() {
  printLine(0, "CAMPUSHUB LOCKER v1");
  String s1 = compartments[0].occupied ? "1:CO DO" : "1:TRONG";
  String s2 = compartments[1].occupied ? "2:CO DO" : "2:TRONG";
  printLine(1, s1 + "   " + s2);
  printLine(2, "[A] Gui do [B] Nhan");
  printLine(3, "Chon che do (A/B)...");
}

void showInputScreen() {
  printLine(0, currentMode == MODE_DEPOSIT ? "CHE DO: GUI DO" : "CHE DO: NHAN DO");
  printLine(1, "Nhap ma 6 so + [#]:");
  printLine(2, "> " + inputBuffer);
  printLine(3, "[*] Huy   [#] OK");
}

void lockCompartment(int idx) {
  compartments[idx].servo.write(0); // 0 do = Khoa chot
}

void unlockCompartment(int idx) {
  compartments[idx].servo.write(90); // 90 do = Mo chot
}

// ===================== XU LY PHA 1: XAC THUC =====================
void handleVerifyCode() {
  if (inputBuffer.length() != 6) {
    beepError();
    printLine(3, "Can du 6 chu so!");
    delay(1200);
    showInputScreen();
    return;
  }

  int foundIdx = -1;
  for (int i = 0; i < 2; i++) {
    if (currentMode == MODE_DEPOSIT && !compartments[i].occupied && inputBuffer == compartments[i].depositCode) {
      foundIdx = i;
      break;
    }
    if (currentMode == MODE_PICKUP && compartments[i].occupied && inputBuffer == compartments[i].pickupPin) {
      foundIdx = i;
      break;
    }
  }

  if (foundIdx == -1) {
    beepError();
    printLine(2, "Ma khong hop le!");
    printLine(3, "Thu lai hoac bam [*]");
    inputBuffer = "";
    delay(1500);
    showInputScreen();
    return;
  }

  // Xac thuc thanh cong -> Pha 1: Mo chot ngan tu
  activeIdx = foundIdx;
  doorWasOpened = isDoorOpen(activeIdx);
  unlockCompartment(activeIdx);
  beepSuccess();
  currentState = STATE_DOOR_OPEN;
  Serial.printf("[PHA 1] Mo chot Ngan %d (Mode: %s)\n",
                compartments[activeIdx].id,
                currentMode == MODE_DEPOSIT ? "GUI DO" : "NHAN DO");
}

// ===================== XU LY PHA 2: CAM BIEN & DONG CUA =====================
void handleDoorOpenState(char key) {
  // Cho phep huy phien bang phim [*] neu chua hoan tat
  if (key == '*') {
    lockCompartment(activeIdx);
    beep(800, 100);
    printLine(3, "Da huy phien!");
    Serial.printf("[HUY] Ngan %d quay ve IDLE\n", compartments[activeIdx].id);
    delay(1200);
    currentState = STATE_IDLE;
    currentMode = MODE_NONE;
    activeIdx = -1;
    showIdleScreen();
    return;
  }

  unsigned long now = millis();
  if (now - lastSensorRead < 300) return;
  lastSensorRead = now;

  bool doorOpen = isDoorOpen(activeIdx);
  if (doorOpen) {
    doorWasOpened = true;
  }

  float weightKg = readWeightKg(activeIdx);
  float distCm = readDistanceCm(activeIdx);
  bool hasWeight = (weightKg >= WEIGHT_THRESHOLD_KG);
  bool hasDist = (distCm <= DIST_THRESHOLD_CM);

  printLine(0, "NGAN " + String(compartments[activeIdx].id) + ": MO CHOT");
  printLine(1, String("Cua: ") + (doorOpen ? "DANG MO" : "DA DONG"));
  char sensorBuf[21];
  snprintf(sensorBuf, sizeof(sensorBuf), "W:%.2fkg KC:%.0fcm", weightKg, distCm);
  printLine(2, String(sensorBuf));

  if (!doorWasOpened) {
    printLine(3, "Hay mo cua ngan tu!");
    return;
  }

  // Nguoi dung da mo cua va gio da gat cong tac dong cua -> Kiem tra Pha 2
  if (doorWasOpened && !doorOpen) {
    if (currentMode == MODE_DEPOSIT) {
      if (hasWeight && hasDist) {
        // Hop le: Ca can va sieu am deu phat hien co vat
        lockCompartment(activeIdx);
        compartments[activeIdx].occupied = true;
        compartments[activeIdx].pickupPin = String(random(100000, 999999));
        beepSuccess();

        printLine(0, "GUI DO THANH CONG!");
        printLine(1, "Ngan " + String(compartments[activeIdx].id) + " da khoa");
        printLine(2, "PIN nhan: " + compartments[activeIdx].pickupPin);
        printLine(3, "Bam phim bat ky...");
        Serial.printf("[PHA 2 OK] Gui do Ngan %d xong! PIN nhan: %s\n",
                      compartments[activeIdx].id,
                      compartments[activeIdx].pickupPin.c_str());

        while (keypad.getKey() == NO_KEY) { delay(50); }
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        activeIdx = -1;
        showIdleScreen();
      } else {
        // Loi cam bien: Chua bo do hoac chi dat lech 1 cam bien
        beepError();
        if (!hasWeight && !hasDist) {
          printLine(3, "LOI: Ngan dang trong!");
        } else if (!hasWeight) {
          printLine(3, "LOI: Can = 0kg!");
        } else {
          printLine(3, "LOI: Sieu am > 20cm!");
        }
        Serial.printf("[PHA 2 FAIL] Gui do that bai (W=%.2fkg, D=%.1fcm)\n", weightKg, distCm);
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(200); }
        errorLedIdx = -1;
        doorWasOpened = false; // Yeu cau mo lai cua de bo do vao
        delay(500);
      }
    } else if (currentMode == MODE_PICKUP) {
      if (!hasWeight && !hasDist) {
        // Hop le: Ca 2 cam bien deu xac nhan ngan da trong
        lockCompartment(activeIdx);
        compartments[activeIdx].occupied = false;
        compartments[activeIdx].pickupPin = "";
        beepSuccess();

        printLine(0, "NHAN DO THANH CONG!");
        printLine(1, "Ngan " + String(compartments[activeIdx].id) + " da khoa");
        printLine(2, "Cam on ban!");
        printLine(3, "");
        Serial.printf("[PHA 2 OK] Nhan do Ngan %d xong!\n", compartments[activeIdx].id);

        delay(2000);
        currentState = STATE_IDLE;
        currentMode = MODE_NONE;
        activeIdx = -1;
        showIdleScreen();
      } else {
        // Loi cam bien: Van con do trong ngan
        beepError();
        printLine(3, "LOI: Hay lay het do!");
        Serial.printf("[PHA 2 FAIL] Con vat trong ngan (W=%.2fkg, D=%.1fcm)\n", weightKg, distCm);
        errorLedIdx = activeIdx;
        for (int b = 0; b < 4; b++) { blinkState = !blinkState; updateStatusLEDs(); delay(200); }
        errorLedIdx = -1;
        doorWasOpened = false; // Yeu cau mo lai cua de lay do
        delay(500);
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

  pinMode(HC595_DS_PIN, OUTPUT);
  pinMode(HC595_SHCP_PIN, OUTPUT);
  pinMode(HC595_STCP_PIN, OUTPUT);

  lcd.init();
  lcd.backlight();
  printLine(0, "Khoi dong he thong..");

  for (int i = 0; i < 2; i++) {
    pinMode(compartments[i].switchPin, INPUT);
    pinMode(compartments[i].echoPin, INPUT);

    compartments[i].servo.attach(compartments[i].servoPin);
    lockCompartment(i);

    compartments[i].scale.begin(compartments[i].hxDtPin, SHARED_SCK_PIN);
    compartments[i].scale.set_scale(HX711_CAL_FACTOR);
    compartments[i].scale.tare();
  }

  Serial.println("=== CampusHub Smart Locker (Hardware Sim) ===");
  Serial.println("Ngan 1 (TRONG) - Ma gui do: 111111");
  Serial.println("Ngan 2 (CO DO) - PIN nhan do: 654321");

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
