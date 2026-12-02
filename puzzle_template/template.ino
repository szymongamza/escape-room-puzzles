#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

/* ================= CONFIG ================= */
/* To jedyna sekcja ktorą zmieniasz miedzy zagadkami/pokojami. */

const char* WIFI_SSID = "chata_tajemnic_aulos"; /* <<< zmien na wifi pokoju */
const char* WIFI_PASS = "U8J9pN4jDdAbYjsijXNSUQDxkm136h"; /* <<< zmien na haslo wifi pokoju */

const char* MQTT_HOST = "192.168.2.100"; /* <<< zmien na IP serwera pokoju */
const int   MQTT_PORT = 1883;

const char* PUZZLE_ID = "aulos-lira"; /* <<< zmien na unikalna nazwe zagadki */

/* ================= MQTT TOPICS ================= */
String topicCmd       = String("chata_tajemnic/") + PUZZLE_ID + "/cmd";
String topicStatus    = String("chata_tajemnic/") + PUZZLE_ID + "/status";
String topicTelemetry = String("chata_tajemnic/") + PUZZLE_ID + "/telemetry";
String topicLogs      = String("chata_tajemnic/") + PUZZLE_ID + "/logs";

/* ================= PUZZLE STATES ================= */
enum PuzzleState { IDLE, RUNNING, SOLVED };
PuzzleState state = IDLE;
unsigned long puzzleStartTime = 0;

/* ================= TEST MODE ================= */
/*
 * Podlacz TEST_MODE_PIN do GND zeby wlaczyc tryb testowy.
 * WiFi/MQTT sa wylaczone — zagadka auto-startuje i po rozwiazaniu
 * automatycznie wraca do RUNNING.
 */
#define TEST_MODE_PIN 4
bool testMode = false;

/* ================= RTOS QUEUES ================= */
/*
 * Jedyny kanal komunikacji miedzy taskami — bez mutexow, bez wspoldzielonych
 * zmiennych pisanych z obu stron.
 *
 *   cmdQueue  (siec -> gra):  komendy przychodzace z MQTT (np. "START")
 *   pubQueue  (gra -> siec):  wiadomosci do wyslania przez MQTT
 *
 * Jesli potrzebujesz przekazac wiecej pol z JSON (np. {"cmd":"SET","value":5}),
 * zmien MqttCommand zeby przechowywala caly payload zamiast tylko cmd.
 */
struct MqttCommand { char cmd[32]; };
struct MqttMessage { char topic[64]; char payload[256]; bool retained; };

static QueueHandle_t cmdQueue;
static QueueHandle_t pubQueue;

/* ================= CLIENTS ================= */
static WiFiClient   wifiClient;
static PubSubClient mqtt(wifiClient);

/* ================= STATE MAPPING ================= */
const char* stateToString(PuzzleState s) {
  switch (s) {
    case IDLE:    return "IDLE";
    case RUNNING: return "RUNNING";
    case SOLVED:  return "SOLVED";
    default:      return "UNKNOWN";
  }
}

/* ================= LOGGING ================= */
/*
 * Wysyla wiadomosc na Serial i do MQTT (przez kolejke).
 * Bezpieczna do wywolania z dowolnego taska.
 */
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
  xQueueSend(pubQueue, &m, 0);  // non-blocking: wiadomosc jest porzucana gdy kolejka pelna
}

/* ================= STATUS ================= */
/*
 * Wysyla aktualny stan zagadki. Wywoluj zawsze gdy zmieniasz "state".
 * Bezpieczna do wywolania z dowolnego taska.
 */
void publishStatus() {
  logMessage(stateToString(state));
  if (testMode) return;

  StaticJsonDocument<128> doc;
  doc["puzzle"] = PUZZLE_ID;
  doc["status"] = stateToString(state);

  MqttMessage m;
  strlcpy(m.topic, topicStatus.c_str(), sizeof(m.topic));
  serializeJson(doc, m.payload, sizeof(m.payload));
  m.retained = true;
  xQueueSend(pubQueue, &m, 0);
}

/* ================= COMMAND HANDLING ================= */
/*
 * Wywolywana przez task gry po odebraniu komendy z kolejki.
 * Mozesz dodawac wlasne komendy wedlug potrzeb.
 */
void handleCommand(const char* cmd) {
  if (strcmp(cmd, "START") == 0) {
    state = RUNNING;
    puzzleStartTime = millis();
    publishStatus();
    /* TODO: inicjalizacja stanu zagadki (liczniki, pozycje, flagi) */
  }
  else if (strcmp(cmd, "RESET") == 0) {
    state = IDLE;
    publishStatus();
    /* TODO: zresetuj stan zagadki */
  }
  else if (strcmp(cmd, "FORCE_SOLVE") == 0) {
    state = SOLVED;
    publishStatus();
    /* TODO: wyzwol efekt rozwiazania (elektrozamek, dzwiek, LED itp.) */
  }
  else {
    logMessage("Nieznana komenda");
  }
}

/* ================= MQTT CALLBACK ================= */
/*
 * Wywolywana przez mqtt.loop() w taskNetworku — NIE dotykaj tu stanu gry.
 * Wypakowujemy tylko pole "cmd" i wrzucamy na kolejke.
 */
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, payload, length)) return;

  const char* cmd = doc["cmd"] | "";
  if (*cmd == '\0') return;

  MqttCommand c;
  strlcpy(c.cmd, cmd, sizeof(c.cmd));
  xQueueSend(cmdQueue, &c, 0);
}

/* ══════════════════════════ TASK: NETWORK (Core 0) ══════════════════════════ */
/*
 * Zarzadza WiFi i MQTT. Dziala na Core 0, niezaleznie od logiki gry.
 * Blokowanie podczas reconnectu nie wplywa na task gry dzialajacy na Core 1.
 */
static void networkTask(void*) {
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(mqttCallback);

  for (;;) {
    /* WiFi — probuj co 15 sekund */
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.begin(WIFI_SSID, WIFI_PASS);
      for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) {
        vTaskDelay(pdMS_TO_TICKS(250));  // czeka na polaczenie przez maks. 10s
      }
      if (WiFi.status() == WL_CONNECTED) {
        Serial.println("[NET] WiFi: polaczono");
      } else {
        WiFi.disconnect();
        vTaskDelay(pdMS_TO_TICKS(15000));
        continue;
      }
    }

    /* MQTT — probuj co 5 sekund */
    if (!mqtt.connected()) {
      if (mqtt.connect(PUZZLE_ID)) {
        mqtt.subscribe(topicCmd.c_str());
        publishStatus();  // poinformuj serwer o aktualnym stanie po (re)polaczeniu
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
/*
 * Glowna logika gry. Jedyny task ktory pisze do zmiennej "state".
 * Odbiera komendy z kolejki i obsluguje sensory/aktuatory.
 *
 * ZASADA: nie uzywaj delay() — blokuje ten task i wszystkie jego peryferia.
 * Uzywaj vTaskDelay() lub wzorca millis().
 */
static void gameTask(void*) {
  if (testMode) {
    state = RUNNING;
    puzzleStartTime = millis();
    logMessage("TEST: zagadka auto-startowana");
  }

  for (;;) {
    /* Odbierz i obslu komendy z sieci */
    MqttCommand c;
    while (xQueueReceive(cmdQueue, &c, 0) == pdTRUE) {
      handleCommand(c.cmd);
    }

    /* ================================================================
     * TWOJA LOGIKA ZAGADKI — IMPLEMENTUJ TUTAJ
     * ================================================================
     *
     * Sprawdzaj sensory tylko gdy state == RUNNING.
     * Gdy zagadka rozwiazana — ustaw state = SOLVED i wywolaj publishStatus().
     */
    if (state == RUNNING) {
      bool zagadkaRozwiazana = false;  /* <<< zastap swoim warunkiem */

      if (zagadkaRozwiazana) {
        state = SOLVED;
        publishStatus();
        /* TODO: wyzwol efekt rozwiazania (elektrozamek, dzwiek, LED itp.) */
      }
    }

    /* Test mode: auto-reset 3 sekundy po rozwiazaniu */
    if (testMode && state == SOLVED) {
      static unsigned long solvedAt = 0;
      if (solvedAt == 0) solvedAt = millis();
      if (millis() - solvedAt >= 3000) {
        solvedAt = 0;
        state = RUNNING;
        puzzleStartTime = millis();
        logMessage("TEST: auto-reset do RUNNING");
        /* TODO: zresetuj stan zagadki */
      }
    }

    /* Telemetria co 5 sekund */
    if (!testMode) {
      static unsigned long lastTelemetry = 0;
      if (millis() - lastTelemetry >= 5000) {
        lastTelemetry = millis();

        StaticJsonDocument<192> doc;
        doc["puzzle"]    = PUZZLE_ID;
        doc["state"]     = stateToString(state);
        doc["uptime"]    = millis() / 1000;
        doc["heap_free"] = ESP.getFreeHeap();
        doc["temp_c"]    = temperatureRead();

        MqttMessage m;
        strlcpy(m.topic, topicTelemetry.c_str(), sizeof(m.topic));
        serializeJson(doc, m.payload, sizeof(m.payload));
        m.retained = false;
        xQueueSend(pubQueue, &m, 0);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(10));  /* ~100 Hz — wystarczy dla wiekszosci sensorow */
  }
}

/* ══════════════════════════ SETUP ═══════════════════════════════════════════ */
void setup() {
  Serial.begin(115200);

  pinMode(TEST_MODE_PIN, INPUT_PULLUP);
  testMode = (digitalRead(TEST_MODE_PIN) == LOW);
  if (testMode) Serial.println("[TEST] Tryb testowy aktywny — WiFi/MQTT wylaczone");

  cmdQueue = xQueueCreate(8,  sizeof(MqttCommand));
  pubQueue = xQueueCreate(16, sizeof(MqttMessage));

  /* TODO: inicjalizacja pinow, sensorow, urzadzen zagadki */
  /* Przyklad:
   *   pinMode(PIN_PRZYCISK, INPUT_PULLUP);
   *   pinMode(PIN_ZAMEK,    OUTPUT);
   */

  /* Task gry na Core 1 (priorytet 2), task sieci na Core 0 (priorytet 1) */
  xTaskCreatePinnedToCore(gameTask, "game", 4096, nullptr, 2, nullptr, 1);
  if (!testMode) {
    xTaskCreatePinnedToCore(networkTask, "network", 6144, nullptr, 1, nullptr, 0);
  }
}

void loop() {
  vTaskDelete(nullptr);  /* usun task Arduino loop — nie jest potrzebny */
}
