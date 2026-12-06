// Tôi đề xuất sử dụng sơ đồ sau cho toàn bộ dự án:
// Thiết bị	GPIO ESP32
// DHT11 DATA	4
// MQ2 AO	34
// Cảm biến lửa DO	15
// Buzzer	13
// HC-SR04 vào TRIG	25
// HC-SR04 vào ECHO	33
// HC-SR04 ra TRIG	32
// HC-SR04 ra ECHO	35
// RC522 SDA/SS	5
// RC522 RST	2
// RC522 SCK	18
// RC522 MISO	19
// RC522 MOSI	23
// Servo vào	26
// Servo ra	27
// OLED SDA	21
// OLED SCL	22

#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <SPI.h>
#include <Preferences.h>

#include <DHT.h>
#include <MFRC522.h>
#include <ESP32Servo.h>

#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ==================================================
// 1. WIFI
// ==================================================

const char* WIFI_SSID = "Smart_Parking";
const char* WIFI_PASSWORD = "88888888";

const char* MQTT_SERVER = "192.168.137.1";
// const char* MQTT_SERVER = "192.168.32.102"; wf p302
const int MQTT_PORT = 1883;

// ==================================================
// 2. MQTT TOPICS
// ==================================================

const char* TOPIC_TELEMETRY = "smartparking/telemetry";
const char* TOPIC_STATUS = "smartparking/status";
const char* TOPIC_EVENT = "smartparking/event";
const char* TOPIC_ALERT = "smartparking/alert";
const char* TOPIC_COMMAND = "smartparking/command";

// ==================================================
// 3. GPIO
// ==================================================

#define DHT_PIN 4
#define DHT_TYPE DHT11

#define MQ2_PIN 34
#define FLAME_PIN 15
#define GAS_THRESHOLD 2000

#define BUZZER_PIN 13

#define ENTRY_TRIG 25
#define ENTRY_ECHO 33

#define EXIT_TRIG 32
#define EXIT_ECHO 35

#define RFID_SS 5
#define RFID_RST 2

#define RFID_SCK 18
#define RFID_MISO 19
#define RFID_MOSI 23

#define ENTRY_SERVO_PIN 26
#define EXIT_SERVO_PIN 27

#define OLED_SDA 21
#define OLED_SCL 22

// ==================================================
// 4. PARKING CONFIG
// ==================================================

const int PARKING_CAPACITY = 10;

const float VEHICLE_DISTANCE = 5.0;

const int BARRIER_CLOSED = 0;
const int BARRIER_OPEN = 90;

const unsigned long PASSAGE_CLEAR_TIME = 1000;
const unsigned long GATE_TIMEOUT = 30000;
const unsigned long ALARM_CLEAR_DELAY = 2000;

// ==================================================
// 5. OBJECTS
// ==================================================

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

DHT dht(DHT_PIN, DHT_TYPE);

MFRC522 rfid(RFID_SS, RFID_RST);

Servo entryServo;
Servo exitServo;

Preferences preferences;

Adafruit_SSD1306 display(
  128,
  64,
  &Wire,
  -1
);

bool oledReady = false;

// ==================================================
// 6. SENSOR DATA
// ==================================================

float temperature = NAN;
float humidity = NAN;

int gasValue = 0;

float entryDistance = -1;
float exitDistance = -1;

bool gasAlert = false;
bool flameAlert = false;

// ==================================================
// 7. PARKING DATA
// ==================================================

int occupiedCount = 0;

String validCards[] = {
  "F587C705",
  "6A9A4A01"
};

const int TOTAL_VALID_CARDS =
  sizeof(validCards) / sizeof(validCards[0]);

String activeCards[10];

int activeCardCount = 0;

// ==================================================
// 8. GATE STATE
// ==================================================

enum GateType {
  NO_GATE,
  ENTRY_GATE,
  EXIT_GATE
};

struct GateState {

  bool isOpen = false;

  unsigned long openedAt = 0;

  unsigned long clearSince = 0;

  bool waitingForPassage = false;

  bool hasSeenVehicle = false;

  String currentUID = "";
};

GateState entryState;
GateState exitState;

GateType currentGate = NO_GATE;
bool emergencyOpen = false;
bool manualEntryOpen = false;
bool manualExitOpen = false;

// ==================================================
// 9. TIMERS
// ==================================================

unsigned long sensorTimer = 0;
unsigned long ultrasonicTimer = 0;
unsigned long mqttTimer = 0;
unsigned long displayTimer = 0;
unsigned long wifiTimer = 0;
unsigned long mqttReconnectTimer = 0;
unsigned long rfidTimer = 0;
unsigned long alarmClearTimer = 0;

const unsigned long SENSOR_INTERVAL = 2000;
const unsigned long ULTRASONIC_INTERVAL = 150;
const unsigned long MQTT_INTERVAL = 2000;
const unsigned long DISPLAY_INTERVAL = 500;

// Forward declarations
void publishStatus();
void publishAlert();
void publishEvent(String event, String uid);
float readDistance(int trigPin, int echoPin);
void closeEntryGate();
void closeExitGate();
void mqttCallback(char* topic, byte* payload, unsigned int length);

// ==================================================
// 10. HELPER
// ==================================================

bool vehicleDetected(float distance) {

  return (
    distance >= 2 &&
    distance <= VEHICLE_DISTANCE
  );
}

bool alarmDetected() {
  return gasAlert || flameAlert;
}

void resetGateStateStruct(GateState& state) {
  state.isOpen = false;
  state.openedAt = 0;
  state.clearSince = 0;
  state.waitingForPassage = false;
  state.hasSeenVehicle = false;
  state.currentUID = "";
}

String getUID() {

  String uid = "";

  for (byte i = 0; i < rfid.uid.size; i++) {

    if (rfid.uid.uidByte[i] < 0x10) {
      uid += "0";
    }

    uid += String(
      rfid.uid.uidByte[i],
      HEX
    );
  }

  uid.toUpperCase();

  return uid;
}

// ==================================================
// 11. BUZZER
// ==================================================

// Phat tieng bip cho buzzer chu dong
void beepBuzzer(
  int times,
  int duration,
  int interval
) {

  for (int i = 0; i < times; i++) {

    digitalWrite(BUZZER_PIN, HIGH);
    delay(duration);

    digitalWrite(BUZZER_PIN, LOW);

    if (i < times - 1) {
      delay(interval);
    }
  }
}

// Xe vao: 2 tieng bip ngan
void buzzerCarEntered() {
  beepBuzzer(2, 150, 150);
}

// Xe ra: 1 tieng bip dai
void buzzerCarExited() {
  beepBuzzer(1, 500, 0);
}

// ==================================================
// 12. RFID VALIDATION
// ==================================================

bool isValidCard(String uid) {

  for (int i = 0; i < TOTAL_VALID_CARDS; i++) {

    String card = validCards[i];
    card.toUpperCase();

    if (uid == card) {
      return true;
    }
  }

  return false;
}

bool isCardActive(String uid) {

  for (int i = 0; i < activeCardCount; i++) {

    if (activeCards[i] == uid) {
      return true;
    }
  }

  return false;
}

// ==================================================
// 13. SAVE PARKING DATA
// ==================================================

void saveParkingData() {

  preferences.putInt("occupied", occupiedCount);
  preferences.putInt("cardCount", activeCardCount);

  for (int i = 0; i < 10; i++) {

    String key = "card" + String(i);

    if (i < activeCardCount) {

      preferences.putString(
        key.c_str(),
        activeCards[i]
      );

    } else {

      preferences.remove(
        key.c_str()
      );
    }
  }
}

void loadParkingData() {

  activeCardCount = preferences.getInt(
    "cardCount",
    0
  );

  activeCardCount = constrain(
    activeCardCount,
    0,
    PARKING_CAPACITY
  );

  for (int i = 0; i < activeCardCount; i++) {

    String key = "card" + String(i);

    activeCards[i] = preferences.getString(
      key.c_str(),
      ""
    );
  }

  occupiedCount = activeCardCount;

  Serial.print("Khoi phuc so xe: ");
  Serial.println(occupiedCount);
}

// ==================================================
// 14. ADD / REMOVE ACTIVE CARD
// ==================================================

bool addActiveCard(String uid) {

  if (activeCardCount >= PARKING_CAPACITY) {
    return false;
  }

  if (isCardActive(uid)) {
    return false;
  }

  activeCards[activeCardCount] = uid;

  activeCardCount++;

  occupiedCount = activeCardCount;

  saveParkingData();

  return true;
}

bool removeActiveCard(String uid) {

  int index = -1;

  for (int i = 0; i < activeCardCount; i++) {

    if (activeCards[i] == uid) {
      index = i;
      break;
    }
  }

  if (index == -1) {
    return false;
  }

  for (int i = index; i < activeCardCount - 1; i++) {
    activeCards[i] = activeCards[i + 1];
  }

  activeCardCount--;

  occupiedCount = activeCardCount;

  saveParkingData();

  return true;
}

// ==================================================
// 15. MQTT PUBLISH
// ==================================================

void publishJSON(
  const char* topic,
  const char* payload
) {

  if (!mqtt.connected()) {
    return;
  }

  mqtt.publish(
    topic,
    payload,
    false
  );
}

void publishEvent(String event, String uid) {

  char json[256];

  snprintf(
    json,
    sizeof(json),
    "{\"event\":\"%s\",\"uid\":\"%s\","
    "\"occupied\":%d,\"available\":%d}",
    event.c_str(),
    uid.c_str(),
    occupiedCount,
    PARKING_CAPACITY - occupiedCount
  );

  publishJSON(TOPIC_EVENT, json);

  Serial.println(json);
}

// ==================================================
// 16. OPEN ENTRY GATE
// ==================================================

bool openEntryGate(String uid) {

  if (emergencyOpen || manualEntryOpen || entryState.isOpen || exitState.isOpen) {
    return false;
  }

  if (alarmDetected()) {
    return false;
  }

  if (occupiedCount >= PARKING_CAPACITY) {

    Serial.println("BAI XE DA DAY!");

    publishEvent("ENTRY_DENIED_FULL", uid);

    return false;
  }

  entryServo.write(BARRIER_OPEN);

  entryState.isOpen = true;
  entryState.openedAt = millis();
  entryState.clearSince = 0;
  entryState.waitingForPassage = true;

  // Cho xe di vao sau khi barie mo
  entryState.hasSeenVehicle = false;

  entryState.currentUID = uid;
  currentGate = ENTRY_GATE;

  Serial.println("MO BARIE VAO");

  publishEvent("ENTRY_GATE_OPEN", uid);

  return true;
}

// ==================================================
// 17. OPEN EXIT GATE
// ==================================================

bool openExitGate(String uid) {

  if (emergencyOpen || manualExitOpen || entryState.isOpen || exitState.isOpen) {
    return false;
  }

  if (alarmDetected()) {
    return false;
  }

  if (occupiedCount <= 0) {

    Serial.println("BAI XE DANG TRONG!");

    publishEvent("EXIT_DENIED_EMPTY", uid);

    return false;
  }

  exitServo.write(BARRIER_OPEN);

  exitState.isOpen = true;
  exitState.openedAt = millis();
  exitState.clearSince = 0;
  exitState.waitingForPassage = true;

  // Cho xe di ra sau khi barie mo
  exitState.hasSeenVehicle = false;

  exitState.currentUID = uid;

  currentGate = EXIT_GATE;

  Serial.println("MO BARIE RA");

  publishEvent("EXIT_GATE_OPEN", uid);

  return true;
}

// ==================================================
// 18. CLOSE GATE
// ==================================================

void closeEntryGate() {

  entryServo.write(BARRIER_CLOSED);

  resetGateStateStruct(entryState);

  currentGate = NO_GATE;

  Serial.println("DONG BARIE VAO");
}

void closeExitGate() {

  exitServo.write(BARRIER_CLOSED);

  resetGateStateStruct(exitState);

  currentGate = NO_GATE;

  Serial.println("DONG BARIE RA");
}

// ==================================================
// 18B. REMOTE GATE CONTROL FROM APP (MQTT COMMAND)
// ==================================================

void handleGateCommand(bool targetEntry, bool targetExit, bool isOpenAction) {
  if (isOpenAction) {
    if (targetEntry) {
      manualEntryOpen = true;
      resetGateStateStruct(entryState);
      entryServo.write(BARRIER_OPEN);
      Serial.println("APP COMMAND: MO CONG VAO");
    }
    if (targetExit) {
      manualExitOpen = true;
      resetGateStateStruct(exitState);
      exitServo.write(BARRIER_OPEN);
      Serial.println("APP COMMAND: MO CONG RA");
    }
    currentGate = NO_GATE;

    if (targetEntry && targetExit) {
      publishEvent("MANUAL_BOTH_OPEN", "APP");
    } else if (targetEntry) {
      publishEvent("MANUAL_ENTRY_OPEN", "APP");
    } else if (targetExit) {
      publishEvent("MANUAL_EXIT_OPEN", "APP");
    }
    publishStatus();
    return;
  }

  // Khong cho dong cua tu App neu dang co canh bao chay / khi gas
  if (alarmDetected() || emergencyOpen) {
    Serial.println("KHONG THE DONG CUA KHI DANG CANH BAO LUA/GAS!");
    publishEvent("MANUAL_CLOSE_BLOCKED_ALERT", "APP");
    publishStatus();
    return;
  }

  if (targetEntry) {
    manualEntryOpen = false;
    closeEntryGate();
    Serial.println("APP COMMAND: DONG CONG VAO");
  }
  if (targetExit) {
    manualExitOpen = false;
    closeExitGate();
    Serial.println("APP COMMAND: DONG CONG RA");
  }

  if (targetEntry && targetExit) {
    publishEvent("MANUAL_BOTH_CLOSE", "APP");
  } else if (targetEntry) {
    publishEvent("MANUAL_ENTRY_CLOSE", "APP");
  } else if (targetExit) {
    publishEvent("MANUAL_EXIT_CLOSE", "APP");
  }
  publishStatus();
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  if (String(topic) != TOPIC_COMMAND) {
    return;
  }

  String msg = "";
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }

  Serial.print("[MQTT CMD] ");
  Serial.println(msg);

  msg.toLowerCase();

  bool targetEntry = (msg.indexOf("\"entry\"") >= 0 || msg.indexOf("\"both\"") >= 0);
  bool targetExit = (msg.indexOf("\"exit\"") >= 0 || msg.indexOf("\"both\"") >= 0);
  bool isOpenAction = (msg.indexOf("\"open\"") >= 0);
  bool isCloseAction = (msg.indexOf("\"close\"") >= 0);

  if ((!targetEntry && !targetExit) || (isOpenAction == isCloseAction)) {
    return;
  }

  handleGateCommand(targetEntry, targetExit, isOpenAction);
}

// ==================================================
// 19. FINISH VEHICLE PASSAGE
// ==================================================

void finishEntryPassage() {

  String uid = entryState.currentUID;

  if (!addActiveCard(uid)) {

    Serial.println("LOI CAP NHAT THE VAO");

    closeEntryGate();

    return;
  }

  Serial.print("XE VAO THANH CONG. So xe hien tai: ");
  Serial.println(occupiedCount);

  // BUZZER: 2 TIENG KHI XE VAO THANH CONG
  buzzerCarEntered();

  publishEvent("CAR_ENTERED", uid);

  closeEntryGate();
}

void finishExitPassage() {

  String uid = exitState.currentUID;

  if (!removeActiveCard(uid)) {

    Serial.println("LOI CAP NHAT THE RA");

    closeExitGate();

    return;
  }

  Serial.print("XE RA THANH CONG. So xe hien tai: ");
  Serial.println(occupiedCount);

  // BUZZER: 1 TIENG DAI KHI XE RA THANH CONG
  buzzerCarExited();

  publishEvent("CAR_EXITED", uid);

  closeExitGate();
}

// ==================================================
// 20. UPDATE GATE
// ==================================================

void updateGates() {

  // Khi dang mo cua khan cap (lua/gas), khong chay timeout dong barie
  if (emergencyOpen) {
    return;
  }

  unsigned long now = millis();

  // ENTRY GATE
  if (entryState.isOpen && !manualEntryOpen) {

    bool detected = vehicleDetected(entryDistance);

    if (detected) {
      if (!entryState.hasSeenVehicle) {
        Serial.println("CONG VAO: DA PHAT HIEN XE");
      }

      entryState.hasSeenVehicle = true;
      entryState.clearSince = 0;
    }

    else if (entryState.hasSeenVehicle) {

      if (entryState.clearSince == 0) {
        entryState.clearSince = now;
      }

      if (now - entryState.clearSince >= PASSAGE_CLEAR_TIME) {
        finishEntryPassage();
      }
    }

    // Timeout neu khong phat hien xe
    if (
      entryState.isOpen &&
      !entryState.hasSeenVehicle &&
      now - entryState.openedAt >= GATE_TIMEOUT
    ) {

      Serial.println("CONG VAO TIMEOUT: KHONG CO XE");

      publishEvent(
        "ENTRY_TIMEOUT_NO_VEHICLE",
        entryState.currentUID
      );

      closeEntryGate();
    }
  }

  // EXIT GATE
  if (exitState.isOpen && !manualExitOpen) {

    bool detected = vehicleDetected(exitDistance);

    if (detected) {

      if (!exitState.hasSeenVehicle) {
        Serial.println("CONG RA: DA PHAT HIEN XE");
      }

      exitState.hasSeenVehicle = true;
      exitState.clearSince = 0;
    }

    else if (exitState.hasSeenVehicle) {

      if (exitState.clearSince == 0) {
        exitState.clearSince = now;
      }

      if (now - exitState.clearSince >= PASSAGE_CLEAR_TIME) {
        finishExitPassage();
      }
    }

    // Timeout neu khong phat hien xe
    if (
      exitState.isOpen &&
      !exitState.hasSeenVehicle &&
      now - exitState.openedAt >= GATE_TIMEOUT
    ) {

      Serial.println("CONG RA TIMEOUT: KHONG CO XE");

      publishEvent(
        "EXIT_TIMEOUT_NO_VEHICLE",
        exitState.currentUID
      );

      closeExitGate();
    }
  }
}

// ==================================================
// 21. RFID PROCESS
// ==================================================

void readRFID() {

  if (emergencyOpen || entryState.isOpen || exitState.isOpen) {
    return;
  }

  if (!rfid.PICC_IsNewCardPresent()) {
    return;
  }

  if (!rfid.PICC_ReadCardSerial()) {
    return;
  }

  rfidTimer = millis();

  String uid = getUID();

  Serial.println();
  Serial.println("========================");
  Serial.println("DA DOC THE RFID");
  Serial.println("UID: " + uid);

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  if (!isValidCard(uid)) {

    Serial.println("THE KHONG HOP LE");

    publishEvent("RFID_INVALID", uid);

    return;
  }

  // THE CHUA CO TRONG BAI: XE VAO
  if (!isCardActive(uid)) {

    Serial.println("XAC DINH: XE VAO BAI");

    if (manualEntryOpen) {
      Serial.println("CONG VAO DANG MO THU CONG TU APP");
      return;
    }

    if (occupiedCount >= PARKING_CAPACITY) {

      Serial.println("BAI XE DA DAY - TU CHOI VAO");

      publishEvent("ENTRY_DENIED_FULL", uid);

      return;
    }

    if (alarmDetected()) {

      Serial.println("CANH BAO MOI TRUONG - CA 2 CUA DANG MO KHAN CAP");

      publishEvent("ENTRY_DENIED_GAS_ALERT", uid);

      return;
    }

    openEntryGate(uid);
  }

  // THE DA CO TRONG BAI: XE RA
  else {

    Serial.println("XAC DINH: XE RA KHOI BAI");

    if (manualExitOpen) {
      Serial.println("CONG RA DANG MO THU CONG TU APP");
      return;
    }

    if (occupiedCount <= 0) {

      Serial.println("BAI XE DANG TRONG");
      publishEvent("EXIT_DENIED_EMPTY", uid);

      return;
    }

    if (alarmDetected()) {

      Serial.println("CANH BAO MOI TRUONG - CA 2 CUA DANG MO KHAN CAP");

      publishEvent("EXIT_DENIED_GAS_ALERT", uid);

      return;
    }

    openExitGate(uid);
  }
}

// ==================================================
// 22. READ ENVIRONMENT SENSORS
// ==================================================

void readEnvironment() {

  // Doc cam bien lua moi vong loop de phat hien canh bao nhanh
  // Nhieu module cam bien lua 4 chan kich hoat muc LOW
  flameAlert = (digitalRead(FLAME_PIN) == LOW);

  if (millis() - sensorTimer < SENSOR_INTERVAL) {
    return;
  }

  sensorTimer = millis();

  temperature = dht.readTemperature();
  humidity = dht.readHumidity();

  gasValue = analogRead(MQ2_PIN);

  gasAlert = gasValue > GAS_THRESHOLD;

  Serial.println("===== ENVIRONMENT =====");

  Serial.print("Temperature: ");
  Serial.println(temperature);

  Serial.print("Humidity: ");
  Serial.println(humidity);

  Serial.print("Gas: ");
  Serial.println(gasValue);

  Serial.print("Flame alert: ");
  Serial.println(flameAlert ? "YES" : "NO");
}

// ==================================================
// 23. READ ULTRASONIC
// ==================================================

void readUltrasonic() {

  if (millis() - ultrasonicTimer < ULTRASONIC_INTERVAL) {
    return;
  }

  ultrasonicTimer = millis();

  entryDistance = readDistance(
    ENTRY_TRIG,
    ENTRY_ECHO
  );

  delay(30);

  exitDistance = readDistance(
    EXIT_TRIG,
    EXIT_ECHO
  );

  static unsigned long distanceDebugTimer = 0;

  if (millis() - distanceDebugTimer >= 1000) {

    distanceDebugTimer = millis();

    Serial.print("Entry distance: ");
    Serial.print(entryDistance);

    Serial.print(" cm | Exit distance: ");
    Serial.print(exitDistance);

    Serial.println(" cm");
  }
}

// ==================================================
// 24. ULTRASONIC FUNCTION
// ==================================================

float readDistance(
  int trigPin,
  int echoPin
) {

  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);

  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);

  digitalWrite(trigPin, LOW);

  long duration = pulseIn(
    echoPin,
    HIGH,
    25000
  );

  if (duration == 0) {
    return -1;
  }

  return duration * 0.0343 / 2;
}

// ==================================================
// 25. BUZZER & EMERGENCY GATES
// ==================================================

void updateWarning() {

  bool warning = alarmDetected();

  digitalWrite(
    BUZZER_PIN,
    warning ? HIGH : LOW
  );

  if (warning) {
    alarmClearTimer = 0;

    if (!emergencyOpen) {
      emergencyOpen = true;
      manualEntryOpen = false;
      manualExitOpen = false;

      // Xoa trang thai cho RFID neu truoc do co cong dang mo
      resetGateStateStruct(entryState);
      resetGateStateStruct(exitState);
      currentGate = NO_GATE;

      entryServo.write(BARRIER_OPEN);
      exitServo.write(BARRIER_OPEN);

      Serial.println("CANH BAO LUA/GAS: TU DONG MO CA 2 CUA!");

      publishAlert();
      publishStatus();
    }
    return;
  }

  // Khi het lua va khi gas: cho on dinh ALARM_CLEAR_DELAY (2s) roi moi dong ca 2 cua
  if (emergencyOpen) {
    if (alarmClearTimer == 0) {
      alarmClearTimer = millis();
    }

    if (millis() - alarmClearTimer >= ALARM_CLEAR_DELAY) {
      emergencyOpen = false;
      manualEntryOpen = false;
      manualExitOpen = false;
      alarmClearTimer = 0;

      closeEntryGate();
      closeExitGate();

      Serial.println("MOI TRUONG AN TOAN: DONG CA 2 CUA!");

      publishAlert();
      publishStatus();
    }
  }
}

// ==================================================
// 26. OLED DISPLAY
// ==================================================

void updateOLED() {

  if (!oledReady) {
    return;
  }

  if (millis() - displayTimer < DISPLAY_INTERVAL) {
    return;
  }

  displayTimer = millis();

  display.clearDisplay();

  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);

  display.setCursor(0, 0);

  display.println("SMART PARKING");
  display.println("---------------------");

  display.print("Temp: ");

  if (isnan(temperature)) {
    display.println("--");
  } else {
    display.print(temperature, 1);
    display.println(" C");
  }

  display.print("Humidity: ");

  if (isnan(humidity)) {
    display.println("--");
  } else {
    display.print(humidity, 1);
    display.println(" %");
  }

  display.print("Gas: ");
  display.println(gasValue);

  display.print("Cars: ");
  display.print(occupiedCount);
  display.print("/");
  display.println(PARKING_CAPACITY);

  display.print("Free: ");
  display.println(PARKING_CAPACITY - occupiedCount);

  if (flameAlert) {

    display.println("FLAME! 2 GATES OPEN");

  } else if (gasAlert) {

    display.println("GAS! 2 GATES OPEN");

  } else if (occupiedCount >= PARKING_CAPACITY) {

    display.println("PARKING FULL");

  } else {

    display.println("SYSTEM NORMAL");
  }

  display.display();
}

// ==================================================
// 27. MQTT TELEMETRY
// ==================================================

void publishTelemetry() {

  char json[256];

  float t = isnan(temperature) ? 0 : temperature;
  float h = isnan(humidity) ? 0 : humidity;

  snprintf(
    json,
    sizeof(json),
    "{\"temperature\":%.1f,"
    "\"humidity\":%.1f,"
    "\"gas\":%d,"
    "\"flame\":%s}",
    t,
    h,
    gasValue,
    flameAlert ? "true" : "false"
  );

  publishJSON(TOPIC_TELEMETRY, json);
}

// ==================================================
// 28. MQTT PARKING STATUS
// ==================================================

void publishStatus() {

  char json[256];

  snprintf(
    json,
    sizeof(json),
    "{\"capacity\":%d,"
    "\"occupied\":%d,"
    "\"available\":%d,"
    "\"entry_gate\":\"%s\","
    "\"exit_gate\":\"%s\"}",
    PARKING_CAPACITY,
    occupiedCount,
    PARKING_CAPACITY - occupiedCount,
    (entryState.isOpen || manualEntryOpen || emergencyOpen) ? "OPEN" : "CLOSED",
    (exitState.isOpen || manualExitOpen || emergencyOpen) ? "OPEN" : "CLOSED"
  );

  publishJSON(TOPIC_STATUS, json);
}

// ==================================================
// 29. MQTT ALERT
// ==================================================

void publishAlert() {

  static bool previousGas = false;
  static bool previousFlame = false;

  if (previousGas == gasAlert && previousFlame == flameAlert) {
    return;
  }

  previousGas = gasAlert;
  previousFlame = flameAlert;

  char json[128];

  snprintf(
    json,
    sizeof(json),
    "{\"gas_alert\":%s,"
    "\"flame_alert\":%s}",
    gasAlert ? "true" : "false",
    flameAlert ? "true" : "false"
  );

  publishJSON(TOPIC_ALERT, json);

  publishEvent(
    alarmDetected() ? "ENVIRONMENT_WARNING" :
    "ENVIRONMENT_NORMAL",
    ""
  );
}

// ==================================================
// 30. WIFI
// ==================================================

void connectWiFi() {

  if (WiFi.status() == WL_CONNECTED) {
    return;
  }

  if (millis() - wifiTimer < 10000) {
    return;
  }

  wifiTimer = millis();

  Serial.println("Connecting WiFi...");

  WiFi.mode(WIFI_STA);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD
  );
}

// ==================================================
// 31. MQTT CONNECTION
// ==================================================

void connectMQTT() {

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  if (mqtt.connected()) {
    return;
  }

  if (millis() - mqttReconnectTimer < 5000) {
    return;
  }

  mqttReconnectTimer = millis();

  String clientId =
    "SmartParking-" +
    String((uint32_t)ESP.getEfuseMac(), HEX);

  Serial.println("Connecting HiveMQ...");

  if (mqtt.connect(clientId.c_str())) {

    Serial.println("HIVEMQ CONNECTED!");

    mqtt.subscribe(TOPIC_COMMAND);
    Serial.print("Subscribed: ");
    Serial.println(TOPIC_COMMAND);

    publishEvent(
      "SMART_PARKING_ONLINE",
      ""
    );

  } else {

    Serial.print("MQTT ERROR: ");
    Serial.println(mqtt.state());
  }
}

// ==================================================
// 32. MQTT UPDATE
// ==================================================

void updateMQTT() {

  if (!mqtt.connected()) {
    return;
  }

  if (millis() - mqttTimer < MQTT_INTERVAL) {
    return;
  }

  mqttTimer = millis();

  publishTelemetry();
  publishStatus();
  publishAlert();
}

// ==================================================
// 33. SETUP
// ==================================================

void setup() {

  Serial.begin(115200);

  Serial.println();
  Serial.println("SMART PARKING START");

  // GPIO
  pinMode(MQ2_PIN, INPUT);
  pinMode(FLAME_PIN, INPUT);

  pinMode(BUZZER_PIN, OUTPUT);

  pinMode(ENTRY_TRIG, OUTPUT);
  pinMode(ENTRY_ECHO, INPUT);

  pinMode(EXIT_TRIG, OUTPUT);
  pinMode(EXIT_ECHO, INPUT);

  digitalWrite(BUZZER_PIN, LOW);

  digitalWrite(ENTRY_TRIG, LOW);
  digitalWrite(EXIT_TRIG, LOW);

  // ADC
  analogReadResolution(12);

  analogSetPinAttenuation(
    MQ2_PIN,
    ADC_11db
  );

  // DHT
  dht.begin();

  // OLED
  Wire.begin(
    OLED_SDA,
    OLED_SCL
  );

  oledReady = display.begin(
    SSD1306_SWITCHCAPVCC,
    0x3C
  );

  if (oledReady) {

    display.clearDisplay();

    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);

    display.setCursor(0, 0);

    display.println("SMART PARKING");
    display.println("INITIALIZING...");

    display.display();
  }

  // RFID
  SPI.begin(
    RFID_SCK,
    RFID_MISO,
    RFID_MOSI,
    RFID_SS
  );

  rfid.PCD_Init();

  Serial.println("RFID READY");

  // SERVO
  entryServo.setPeriodHertz(50);
  exitServo.setPeriodHertz(50);

  entryServo.attach(
    ENTRY_SERVO_PIN,
    500,
    2400
  );

  exitServo.attach(
    EXIT_SERVO_PIN,
    500,
    2400
  );

  entryServo.write(BARRIER_CLOSED);
  exitServo.write(BARRIER_CLOSED);

  // STORAGE
  preferences.begin(
    "parking",
    false
  );

  loadParkingData();

  // MQTT
  mqtt.setServer(
    MQTT_SERVER,
    MQTT_PORT
  );

  mqtt.setBufferSize(512);
  mqtt.setCallback(mqttCallback);

  // WIFI
  WiFi.mode(WIFI_STA);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD
  );

  Serial.println("FLAME SENSOR READY - DO: GPIO15, MQ2 AO: GPIO34");

  Serial.println("SMART PARKING READY");

  Serial.println(
    "RFID: UID chua co trong bai = VAO; UID da co trong bai = RA"
  );

  Serial.println(
    "Quet the doc lap voi cam bien sieu am."
  );

  Serial.println(
    "BUZZER: Xe vao = 2 bip; Xe ra = 1 bip dai"
  );
}

// ==================================================
// 34. LOOP
// ==================================================

void loop() {

  // WiFi
  connectWiFi();

  // MQTT
  connectMQTT();

  if (mqtt.connected()) {
    mqtt.loop();
  }

  // Read sensors
  readEnvironment();

  readUltrasonic();

  // RFID
  readRFID();

  // Gate control
  updateGates();

  // Warning & Emergency Gates
  updateWarning();

  // OLED
  updateOLED();

  // MQTT data
  updateMQTT();
}
