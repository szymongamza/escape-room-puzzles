#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <FastLED.h>

/* ─── CONFIG ──────────────────────────────────────────────────────────────── */
const char* WIFI_SSID = "chata_tajemnic_aulos";          // <<< zmien
const char* WIFI_PASS = "U8J9pN4jDdAbYjsijXNSUQDxkm136h"; // <<< zmien
const char* MQTT_HOST = "192.168.2.100";                  // <<< zmien
const int   MQTT_PORT = 1883;
const char* PUZZLE_ID = "simon-says";                     // <<< zmien

/* ─── GAME CONFIG ─────────────────────────────────────────────────────────── */
#define NUM_BUTTONS       6
#define REQUIRED_WINS     6     // ile rund gracz musi zalicyc zeby wygrac
#define SHOW_ON_MS        600   // ms swiecenia przycisku podczas odtwarzania wzorca
#define SHOW_OFF_MS       250   // ms przerwy miedzy przyciskami podczas odtwarzania
#define INPUT_TIMEOUT_MS  5000  // ms na kazde wcisniecie przycisku przez gracza
#define FEEDBACK_MS       300   // ms swiecenia po poprawnym wcisnieciu
#define FAIL_ANIM_MS      900   // ms czerwonego blysku po bledzie
#define SUCCESS_ANIM_MS   700   // ms zielonego blysku po zaliczeniu rundy
#define WIN_ANIM_MS       3000  // ms animacji tecza po wygraniu

/* ─── LED CONFIG ──────────────────────────────────────────────────────────── */
#define LED_DATA_PIN   5
#define LED_BRIGHTNESS 150
#define NUM_LEDS       114      // 6x19

//                              btn:  0   1   2   3   4   5
const int LED_START[NUM_BUTTONS] = {  0, 19, 38, 57, 76, 95 };
const int LED_COUNT[NUM_BUTTONS] = { 19, 19, 19, 19, 19, 19 };

const CRGB BUTTON_COLORS[NUM_BUTTONS] = {
  CRGB::Red,
  CRGB(0,   210,   0),   // zielony
  CRGB::Blue,
  CRGB::Yellow,
  CRGB(255, 120,   0),   // pomaranczowy
  CRGB(170,   0, 255),   // fioletowy
};

CRGB leds[NUM_LEDS];

/* ─── BUTTON CONFIG ───────────────────────────────────────────────────────── */
// INPUT_PULLUP: przyciski lacz pin do GND
const int BUTTON_PINS[NUM_BUTTONS] = { 32, 33, 25, 26, 27, 13 };

/* ─── TEST MODE ───────────────────────────────────────────────────────────── */
// Podlacz pin do GND zeby wlaczyc tryb testowy (bez WiFi/MQTT, auto-start i auto-reset).
#define TEST_MODE_PIN 4
bool testMode = false;

/* ─── MQTT TOPICS ─────────────────────────────────────────────────────────── */
String baseTopic      = String("chata_tajemnic/") + PUZZLE_ID + "/";
String topicCmd       = baseTopic + "cmd";
String topicStatus    = baseTopic + "status";
String topicTelemetry = baseTopic + "telemetry";
String topicLogs      = baseTopic + "logs";
String topicDebug     = baseTopic + "debug";

/* ─── PUZZLE STATE ────────────────────────────────────────────────────────── */
enum PuzzleState { IDLE, RUNNING, SOLVED };
PuzzleState puzzleState   = IDLE;
unsigned long puzzleStartTime = 0;

/* ─── GAME PHASE ──────────────────────────────────────────────────────────── */
enum GamePhase {
  PHASE_IDLE,
  PHASE_SHOW_SEQUENCE,  // ESP odtwarza wzorzec
  PHASE_PLAYER_INPUT,   // gracz powtarza wzorzec
  PHASE_FEEDBACK,       // krotkie swiecenie po poprawnym wcisnieciu
  PHASE_SUCCESS_ANIM,   // zielony blysk — runda zaliczona
  PHASE_FAIL_ANIM,      // czerwony blysk — blad lub timeout
  PHASE_WIN_ANIM,       // tecza — zagadka rozwiazana
};

GamePhase     gamePhase      = PHASE_IDLE;
int           pattern[REQUIRED_WINS];   // losowy wzorzec na cala gre
int           currentLevel   = 1;       // aktualna dlugosc odgrywanej sekwencji
int           showIndex      = 0;       // ktorý przycisk jest teraz pokazywany
int           inputIndex     = 0;       // ile przyciskow gracz juz poprawnie wcisnal
bool          buttonLit      = false;   // czy przycisk jest teraz zaswiecony podczas odtwarzania
bool          solvePublished = false;
unsigned long phaseTimer     = 0;

/* ─── BUTTON DEBOUNCE ─────────────────────────────────────────────────────── */
#define DEBOUNCE_MS 30
bool          btnPrev[NUM_BUTTONS]      = {};
bool          btnStable[NUM_BUTTONS]    = {};
unsigned long btnDebounceTs[NUM_BUTTONS] = {};

/* ─── RTOS QUEUES ─────────────────────────────────────────────────────────── */
struct MqttCommand { char cmd[32]; };
struct MqttMessage { char topic[64]; char payload[256]; bool retained; };

static QueueHandle_t cmdQueue;
static QueueHandle_t pubQueue;

/* ─── NETWORK CLIENTS ─────────────────────────────────────────────────────── */
static WiFiClient   wifiClient;
static PubSubClient mqtt(wifiClient);


/* ══════════════════════════ LED HELPERS ══════════════════════════════════════ */

void lightButton(int btn, CRGB color) {
  int start = LED_START[btn];
  int count = LED_COUNT[btn];
  for (int i = 0; i < count; i++) leds[start + i] = color;
}

void clearButton(int btn) { lightButton(btn, CRGB::Black); }

void clearAll() {
  FastLED.clear();
  FastLED.show();
}

void showAll(CRGB color) {
  for (int i = 0; i < NUM_BUTTONS; i++) lightButton(i, color);
  FastLED.show();
}


/* ══════════════════════════ LOGGING / STATUS ═════════════════════════════════ */

const char* stateToString(PuzzleState s) {
  switch (s) {
    case IDLE:    return "IDLE";
    case RUNNING: return "RUNNING";
    case SOLVED:  return "SOLVED";
    default:      return "UNKNOWN";
  }
}

const char* phaseToString(GamePhase p) {
  switch (p) {
    case PHASE_IDLE:          return "IDLE";
    case PHASE_SHOW_SEQUENCE: return "SHOW_SEQUENCE";
    case PHASE_PLAYER_INPUT:  return "PLAYER_INPUT";
    case PHASE_FEEDBACK:      return "FEEDBACK";
    case PHASE_SUCCESS_ANIM:  return "SUCCESS_ANIM";
    case PHASE_FAIL_ANIM:     return "FAIL_ANIM";
    case PHASE_WIN_ANIM:      return "WIN_ANIM";
    default:                  return "UNKNOWN";
  }
}

void logMessage(const char* msg) {
  Serial.print("[LOG] ");
  Serial.println(msg);

  if (testMode) return;

  StaticJsonDocument<192> doc;
  doc["puzzle"]  = PUZZLE_ID;
  doc["message"] = msg;
  doc["uptime"]  = millis() / 1000;

  MqttMessage m;
  strlcpy(m.topic, topicLogs.c_str(), sizeof(m.topic));
  serializeJson(doc, m.payload, sizeof(m.payload));
  m.retained = false;
  xQueueSend(pubQueue, &m, 0);
}

void publishStatus() {
  StaticJsonDocument<192> doc;
  doc["puzzle"] = PUZZLE_ID;
  doc["status"] = stateToString(puzzleState);
  doc["level"]  = currentLevel;

  MqttMessage m;
  strlcpy(m.topic, topicStatus.c_str(), sizeof(m.topic));
  serializeJson(doc, m.payload, sizeof(m.payload));
  m.retained = true;
  if (!testMode) xQueueSend(pubQueue, &m, 0);

  logMessage(stateToString(puzzleState));
}

void publishDebug() {
  if (testMode) return;

  // Snapshot of all hardware and game state — sent once on demand (cmd DEBUG).
  StaticJsonDocument<384> doc;
  doc["puzzle"]      = PUZZLE_ID;
  doc["phase"]       = phaseToString(gamePhase);
  doc["level"]       = currentLevel;
  doc["input_index"] = inputIndex;
  doc["rssi"]        = WiFi.RSSI();
  doc["heap_free"]   = ESP.getFreeHeap();
  doc["uptime"]      = millis() / 1000;

  JsonArray pat = doc.createNestedArray("pattern");
  for (int i = 0; i < REQUIRED_WINS; i++) pat.add(pattern[i]);

  JsonArray btns = doc.createNestedArray("buttons");
  for (int i = 0; i < NUM_BUTTONS; i++) btns.add(digitalRead(BUTTON_PINS[i]) == LOW);

  MqttMessage m;
  strlcpy(m.topic, topicDebug.c_str(), sizeof(m.topic));
  serializeJson(doc, m.payload, sizeof(m.payload));
  m.retained = false;
  xQueueSend(pubQueue, &m, 0);

  logMessage("DEBUG snapshot sent");
}


/* ══════════════════════════ BUTTON READING ═══════════════════════════════════ */

// Zwraca true jednorazowo przy wcisnieciu (zbocze narastajace).
bool readButtonPress(int btn) {
  bool raw = (digitalRead(BUTTON_PINS[btn]) == LOW);
  unsigned long now = millis();

  if (raw != btnPrev[btn]) {
    btnDebounceTs[btn] = now;
    btnPrev[btn]       = raw;
  }

  if (now - btnDebounceTs[btn] < DEBOUNCE_MS) return false;

  bool pressed    = raw && !btnStable[btn];
  btnStable[btn]  = raw;
  return pressed;
}


/* ══════════════════════════ GAME PHASES ══════════════════════════════════════ */

void generatePattern() {
  for (int i = 0; i < REQUIRED_WINS; i++) pattern[i] = random(0, NUM_BUTTONS);
}

/* ─────────────────────────────────────────────────────────────────────────── */

void startShowSequence() {
  gamePhase  = PHASE_SHOW_SEQUENCE;
  showIndex  = 0;
  buttonLit  = false;
  clearAll();
  phaseTimer = millis();

  char buf[48];
  snprintf(buf, sizeof(buf), "Runda %d / %d", currentLevel, REQUIRED_WINS);
  logMessage(buf);
}

void startPlayerInput() {
  gamePhase  = PHASE_PLAYER_INPUT;
  inputIndex = 0;
  phaseTimer = millis();
}

void startFail() {
  gamePhase = PHASE_FAIL_ANIM;
  showAll(CRGB::Red);
  phaseTimer = millis();
  logMessage("Blad — nowy wzorzec, start od nowa");
}

void startSuccess() {
  gamePhase = PHASE_SUCCESS_ANIM;
  showAll(CRGB(0, 255, 0));
  phaseTimer = millis();

  char buf[40];
  snprintf(buf, sizeof(buf), "Runda %d zaliczona!", currentLevel);
  logMessage(buf);
}

void startWin() {
  gamePhase  = PHASE_WIN_ANIM;
  phaseTimer = millis();
  logMessage("Zagadka rozwiazana!");
}

/* ─── odtwarzanie wzorca ────────────────────────────────────────────────────── */
void updateShowSequence() {
  unsigned long now = millis();

  if (buttonLit) {
    if (now - phaseTimer >= SHOW_ON_MS) {
      clearButton(pattern[showIndex]);
      FastLED.show();
      showIndex++;
      phaseTimer = now;
      buttonLit  = false;

      if (showIndex >= currentLevel) {
        startPlayerInput();
      }
    }
  } else {
    if (now - phaseTimer >= SHOW_OFF_MS) {
      int btn = pattern[showIndex];
      lightButton(btn, BUTTON_COLORS[btn]);
      FastLED.show();
      phaseTimer = now;
      buttonLit  = true;
    }
  }
}

/* ─── wejscie gracza ────────────────────────────────────────────────────────── */
void updatePlayerInput() {
  unsigned long now = millis();

  if (now - phaseTimer >= INPUT_TIMEOUT_MS) {
    startFail();
    return;
  }

  for (int i = 0; i < NUM_BUTTONS; i++) {
    if (!readButtonPress(i)) continue;

    if (i == pattern[inputIndex]) {
      lightButton(i, BUTTON_COLORS[i]);
      FastLED.show();
      inputIndex++;

      if (inputIndex >= currentLevel) {
        if (currentLevel >= REQUIRED_WINS) {
          startWin();
        } else {
          startSuccess();
        }
      } else {
        gamePhase  = PHASE_FEEDBACK;
        phaseTimer = now;
      }
    } else {
      startFail();
    }
    return;   // przetwarzamy jeden przycisk na iteracje
  }
}

/* ─── krotkie swiecenie po poprawnym wcisnieciu ─────────────────────────────── */
void updateFeedback() {
  if (millis() - phaseTimer >= FEEDBACK_MS) {
    clearButton(pattern[inputIndex - 1]);
    FastLED.show();
    gamePhase  = PHASE_PLAYER_INPUT;
    phaseTimer = millis();   // reset timeoutu dla nastepnego wcisniecia
  }
}

/* ─── animacja sukcesu miedzy rundami ──────────────────────────────────────── */
void updateSuccessAnim() {
  if (millis() - phaseTimer >= SUCCESS_ANIM_MS) {
    currentLevel++;
    startShowSequence();
  }
}

/* ─── animacja porazki ──────────────────────────────────────────────────────── */
void updateFailAnim() {
  if (millis() - phaseTimer >= FAIL_ANIM_MS) {
    generatePattern();
    currentLevel = 1;
    startShowSequence();
  }
}

/* ─── animacja wygranej (tecza) ─────────────────────────────────────────────── */
void updateWinAnim() {
  unsigned long now = millis();

  static uint8_t       hue       = 0;
  static unsigned long lastFrame = 0;

  if (now - lastFrame >= 20) {
    lastFrame = now;
    fill_rainbow(leds, NUM_LEDS, hue, 7);
    FastLED.show();
    hue++;
  }

  if (!solvePublished && now - phaseTimer >= WIN_ANIM_MS) {
    solvePublished = true;
    puzzleState    = SOLVED;
    publishStatus();
  }

  if (testMode && solvePublished && now - phaseTimer >= WIN_ANIM_MS + 2000) {
    Serial.println("[TEST] Auto-reset — nowa gra");
    puzzleState     = RUNNING;
    puzzleStartTime = millis();
    solvePublished  = false;
    generatePattern();
    currentLevel    = 1;
    startShowSequence();
  }
}

/* ─── dispatcher ────────────────────────────────────────────────────────────── */
void updateGame() {
  switch (gamePhase) {
    case PHASE_SHOW_SEQUENCE: updateShowSequence(); break;
    case PHASE_PLAYER_INPUT:  updatePlayerInput();  break;
    case PHASE_FEEDBACK:      updateFeedback();      break;
    case PHASE_SUCCESS_ANIM:  updateSuccessAnim();   break;
    case PHASE_FAIL_ANIM:     updateFailAnim();      break;
    case PHASE_WIN_ANIM:      updateWinAnim();       break;
    default: break;
  }
}


/* ══════════════════════════ MQTT ═════════════════════════════════════════════ */

void handleCommand(const char* cmd) {
  if (strcmp(cmd, "START") == 0) {
    puzzleState     = RUNNING;
    puzzleStartTime = millis();
    solvePublished  = false;
    generatePattern();
    currentLevel    = 1;
    startShowSequence();
    publishStatus();
  }
  else if (strcmp(cmd, "RESET") == 0) {
    puzzleState = IDLE;
    gamePhase   = PHASE_IDLE;
    clearAll();
    publishStatus();
  }
  else if (strcmp(cmd, "DEBUG") == 0) {
    publishDebug();
  }
  else if (strcmp(cmd, "FORCE_SOLVE") == 0) {
    puzzleState    = SOLVED;
    gamePhase      = PHASE_WIN_ANIM;
    solvePublished = true;
    phaseTimer     = millis();
    publishStatus();
    logMessage("FORCE_SOLVE");
  }
  else {
    logMessage("Nieznana komenda");
  }
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, payload, length)) {
    logMessage("Blad parsowania JSON");
    return;
  }

  const char* cmd = doc["cmd"] | "";
  if (*cmd == '\0') return;

  MqttCommand c;
  strlcpy(c.cmd, cmd, sizeof(c.cmd));
  xQueueSend(cmdQueue, &c, 0);
}


/* ══════════════════════════ TASK: NETWORK (Core 0) ══════════════════════════ */

static void networkTask(void*) {
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(mqttCallback);
  mqtt.setBufferSize(512);

  for (;;) {
    /* WiFi */
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.begin(WIFI_SSID, WIFI_PASS);
      for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) {
        vTaskDelay(pdMS_TO_TICKS(250));
      }
      if (WiFi.status() == WL_CONNECTED) {
        Serial.println("[NET] WiFi: polaczono");
      } else {
        WiFi.disconnect();
        vTaskDelay(pdMS_TO_TICKS(15000));
        continue;
      }
    }

    /* MQTT */
    if (!mqtt.connected()) {
      if (mqtt.connect(PUZZLE_ID)) {
        mqtt.subscribe(topicCmd.c_str());
        publishStatus();
        Serial.println("[NET] MQTT: polaczono");
      } else {
        vTaskDelay(pdMS_TO_TICKS(5000));
        continue;
      }
    }

    /* Oproznij kolejke wychodzaca */
    MqttMessage m;
    while (xQueueReceive(pubQueue, &m, 0) == pdTRUE) {
      mqtt.publish(m.topic, (const uint8_t*)m.payload, strlen(m.payload), m.retained);
    }

    mqtt.loop();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}


/* ══════════════════════════ TASK: GAME (Core 1) ═════════════════════════════ */

static void gameTask(void*) {
  if (testMode) {
    puzzleState     = RUNNING;
    puzzleStartTime = millis();
    solvePublished  = false;
    generatePattern();
    currentLevel    = 1;
    startShowSequence();
  }

  for (;;) {
    /* Odbierz komendy z sieci */
    MqttCommand c;
    while (xQueueReceive(cmdQueue, &c, 0) == pdTRUE) {
      handleCommand(c.cmd);
    }

    if (gamePhase != PHASE_IDLE) {
      updateGame();
    }

    /* Telemetria co 5 sekund */
    if (!testMode) {
      static unsigned long lastTelemetry = 0;
      if (millis() - lastTelemetry >= 5000) {
        lastTelemetry = millis();

        StaticJsonDocument<256> doc;
        doc["puzzle"]    = PUZZLE_ID;
        doc["state"]     = stateToString(puzzleState);
        doc["phase"]     = phaseToString(gamePhase);
        doc["level"]     = currentLevel;
        doc["uptime"]    = millis() / 1000;
        doc["heap_free"] = ESP.getFreeHeap();
        doc["rssi"]      = WiFi.RSSI();
        doc["temp_c"]    = temperatureRead();

        MqttMessage m;
        strlcpy(m.topic, topicTelemetry.c_str(), sizeof(m.topic));
        serializeJson(doc, m.payload, sizeof(m.payload));
        m.retained = false;
        xQueueSend(pubQueue, &m, 0);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}


/* ══════════════════════════ SETUP / LOOP ═════════════════════════════════════ */

void setup() {
  Serial.begin(115200);
  randomSeed(esp_random());

  pinMode(TEST_MODE_PIN, INPUT_PULLUP);
  testMode = (digitalRead(TEST_MODE_PIN) == LOW);
  if (testMode) Serial.println("[TEST] Tryb testowy aktywny — WiFi/MQTT wylaczone");

  for (int i = 0; i < NUM_BUTTONS; i++) {
    pinMode(BUTTON_PINS[i], INPUT_PULLUP);
  }

1222222  FastLED.addLeds<WS2812B, LED_DATA_PIN, GRB>(leds, NUM_LEDS);
  FastLED.setBrightness(LED_BRIGHTNESS);
  FastLED.clear();
  FastLED.show();

  cmdQueue = xQueueCreate(8,  sizeof(MqttCommand));
  pubQueue = xQueueCreate(16, sizeof(MqttMessage));

  xTaskCreatePinnedToCore(gameTask, "game", 4096, nullptr, 2, nullptr, 1);
  if (!testMode) {
    xTaskCreatePinnedToCore(networkTask, "network", 6144, nullptr, 1, nullptr, 0);
  }
}

void loop() {
  vTaskDelete(nullptr);
}
