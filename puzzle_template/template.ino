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
/*
 * MQTT to protokol komunikacyjny dzialajacy na zasadzie "skrzynki pocztowej".
 * Urzadzenia wysylaja wiadomosci do "tematow" (topics) i subskrybuja tematy
 * zeby otrzymywac wiadomosci. Serwer gry jest centralnym posrednikiem.
 *
 * Ta zagadka uzywa czterech tematow (budowanych automatycznie z PUZZLE_ID):
 *   .../cmd       - serwer wysyla tu komendy do zagadki (my nasluchujemy)
 *   .../status    - my wysylamy tu informacje o zmianie stanu
 *   .../telemetry - my wysylamy tu "bicie serca" co 5 sekund
 *   .../logs      - my wysylamy tu wiadomosci diagnostyczne
 *
 * Nie musisz tu nic zmieniac.
 */
String topicCmd       = String("chata_tajemnic/") + PUZZLE_ID + "/cmd";
String topicStatus    = String("chata_tajemnic/") + PUZZLE_ID + "/status";
String topicTelemetry = String("chata_tajemnic/") + PUZZLE_ID + "/telemetry";
String topicLogs      = String("chata_tajemnic/") + PUZZLE_ID + "/logs";

/* ================= PUZZLE STATES ================= */
/*
 * Zagadka zawsze jest w jednym z ponizszych stanow.
 * Mozesz dodawac wlasne (np. SHOW_HINT) - podswietlenie jakiegos pola jako podpowiedz?
 */
enum PuzzleState {
  IDLE,    /* zagadka zablokowana, czeka na komende START od serwera */
  RUNNING, /* zagadka aktywna - gracz moze ja rozwiazac              */
  SOLVED,  /* zagadka rozwiazana                                     */
};

PuzzleState state = IDLE;
unsigned long puzzleStartTime = 0;

/* ================= CLIENTS ================= */
/* Wewnetrzne obiekty polaczenia */
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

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
 * Wysyla wiadomosc tekstowa do serwera
 * oraz na monitor szeregowy (Serial) - dziala zawsze, nawet bez polaczenia MQTT.
 * Uzywaj do informowania o waznych zdarzeniach w zagadce.
 */
void logMessage(const char* msg) {
  Serial.print("[LOG] ");
  Serial.println(msg);

  if (!mqtt.connected()) return;

  /* 192 bajty: PubSubClient ma domyslny limit pakietu 256 B.
   * Odejmujac naglowek MQTT (2B) + dlugosc tematu (2B) + temat "…/logs" (30B) = 34B narzutu,
   * zostaje 222B na payload - 192B daje bezpieczny margines. */
  StaticJsonDocument<192> doc;
  doc["puzzle"]  = PUZZLE_ID;
  doc["message"] = msg;
  doc["uptime"]  = millis() / 1000;

  char buffer[192];
  serializeJson(doc, buffer, sizeof(buffer));
  mqtt.publish(topicLogs.c_str(), buffer);
}

/* ================= STATUS ================= */
/*
 * Wysyla aktualny stan zagadki do serwera.
 * Wywoluj zawsze gdy zmieniasz zmienna "state" - serwer musi o tym wiedziec.
 */
void publishStatus() {
  StaticJsonDocument<128> doc;
  doc["puzzle"] = PUZZLE_ID;
  doc["status"] = stateToString(state);

  char buffer[128];
  serializeJson(doc, buffer, sizeof(buffer)); /* zawsze podaj rozmiar bufora zeby uniknaс przepelnienia */
  mqtt.publish(topicStatus.c_str(), buffer);

  logMessage(stateToString(state));
}

/* ================= COMMAND HANDLING ================= */
/*
 * Serwer moze wyslac komendy do zagadki. Obslugiwane komendy:
 *   START       - aktywuje zagadke (IDLE -> RUNNING)
 *   RESET       - resetuje zagadke do stanu poczatkowego (-> IDLE)
 *   FORCE_SOLVE - wymusza rozwiazanie bez udzialu gracza (-> SOLVED)
 *
 * Mozesz dodawac wlasne komendy wedlug potrzeb.
 */
void handleCommand(JsonDocument& doc) {
  const char* cmd = doc["cmd"] | "";

  if (strcmp(cmd, "START") == 0) {
    state = RUNNING;
    puzzleStartTime = millis();
    publishStatus();
    logMessage("Komenda START odebrana");
  }
  else if (strcmp(cmd, "RESET") == 0) {
    state = IDLE;
    publishStatus();
    logMessage("Komenda RESET odebrana");
    /* TODO: zresetuj tutaj stan swojej zagadki (liczniki, flagi, urzadzenia) */
  }
  else if (strcmp(cmd, "FORCE_SOLVE") == 0) {
    state = SOLVED;
    publishStatus();
    logMessage("Komenda FORCE_SOLVE odebrana");
    /* TODO: wyzwol tutaj efekt rozwiazania (elektrozamek, dzwiek, LED itp.) */
  }
  else {
    logMessage("Nieznana komenda");
  }
}

/* ================= MQTT CALLBACK ================= */
/*
 * Ta funkcja jest wywolywana automatycznie gdy przyjdzie wiadomosc z serwera.
 * Nie wywoluj jej recznie.
 */
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<256> doc;

  DeserializationError err = deserializeJson(doc, payload, length);
  if (err) {
    logMessage("Blad parsowania JSON komendy");
    return;
  }

  handleCommand(doc);
}

/* ================= CONNECT ================= */
/*
 * Ponizsze funkcje zarzadzaja polaczeniem WiFi i MQTT.
 * Sa wywolywane automatycznie w loop() - nie musisz ich wywolywac recznie.
 *
 * Wazne: obie funkcje maja "cooldown" - ograniczenie czestotliwosci prob
 * polaczenia. Bez cooldownu, gdy siec jest niedostepna, kazde wywolanie
 * blokowaloby procesor na kilka sekund i zagadka przestalaby reagowac.
 */

void connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;

  /* Odczekaj 15 sekund miedzy probami - bez tego loop() blokowaloby sie co iteracje */
  static unsigned long lastAttempt = 0;
  if (millis() - lastAttempt < 15000) return;
  lastAttempt = millis();

  logMessage("WiFi: laczenie...");
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    logMessage("WiFi: polaczono");
  } else {
    logMessage("WiFi: timeout - ponowna proba za 15s");
    WiFi.disconnect(); /* wyczysc stan zeby nastepna proba zaczela od nowa */
  }
}

void connectMQTT() {
  if (mqtt.connected()) return;
  if (WiFi.status() != WL_CONNECTED) return;

  /* Odczekaj 5 sekund miedzy probami zeby nie spamowac brokera */
  static unsigned long lastAttempt = 0;
  if (millis() - lastAttempt < 5000) return;
  lastAttempt = millis();

  logMessage("MQTT: laczenie...");

  if (mqtt.connect(PUZZLE_ID)) {
    /* Po polaczeniu subskrybuj temat komend i wyslij aktualny status */
    mqtt.subscribe(topicCmd.c_str());
    logMessage("MQTT: polaczono");
    publishStatus();
  } else {
    /* Kody bledow: https://pubsubclient.knolleary.net/api#state */
    char buf[40];
    snprintf(buf, sizeof(buf), "MQTT: blad polaczenia, kod: %d", mqtt.state());
    logMessage(buf);
  }
}

/* ================= SETUP ================= */

void setup() {
  Serial.begin(115200);
  logMessage("Setup: start");

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(mqttCallback);

  connectWiFi();
  connectMQTT();

  /* TODO: inicjalizacja pinow, sensorow, urzadzen zagadki */
  /* Przyklad:
   *   pinMode(PIN_PRZYCISK, INPUT_PULLUP);
   *   pinMode(PIN_ZAMEK,    OUTPUT);
   */
}

/* ================= LOOP ================= */
/*
 * loop() wykonuje sie nieprzerwanie, setki razy na sekunde.
 *
 * ZASADA: nigdy nie uzywaj delay() - blokuje caly procesor i zagadka
 * przestaje reagowac na komendy serwera i odczyty sensorow.
 *
 * ZAMIAST delay() uzywaj wzorca z millis():
 *
 *   static unsigned long ostatniCzas = 0;
 *   if (millis() - ostatniCzas >= 1000) {   // co 1 sekunde
 *     ostatniCzas = millis();
 *     // ... twoj kod
 *   }
 *
 * millis() zwraca liczbe milisekund od uruchomienia urzadzenia.
 * Odejmowanie (millis() - poprzedniCzas) jest bezpieczne nawet gdy licznik
 * przepelni sie po ~49 dniach - arytmetyka unsigned int zawija sie poprawnie.
 */
void loop() {
  connectWiFi();
  connectMQTT();
  mqtt.loop(); /* przetwarza przychodzace wiadomosci MQTT - musi byc wywolywane regularnie */

  /* ================================================================
   * TWOJA LOGIKA ZAGADKI - IMPLEMENTUJ TUTAJ
   * ================================================================
   *
   * Sprawdzaj stan: tylko gdy state == RUNNING zagadka jest aktywna.
   * Gdy gracz rozwiaze zagadke - ustaw state = SOLVED i wywolaj publishStatus().
   *
   * Przyklad struktury (zastap swoją logika):
   */
  if (state == RUNNING) {

    /* TODO: odczytaj sensory i sprawdz warunek rozwiazania */
    bool zagadkaRozwiazana = false; /* <<< zastap swoim warunkiem */

    if (zagadkaRozwiazana) {
      state = SOLVED;
      publishStatus();
      logMessage("Zagadka rozwiazana przez gracza");
      /* TODO: wyzwol efekt rozwiazania (elektrozamek, dzwiek, LED itp.) */
    }
  }

  /* ================================================================
   * TELEMETRIA
   * Wysyla "bicie serca" co 5 sekund zeby serwer wiedzial ze ESP32 zyje + informacje diagnostyczne.
   * ================================================================ */
  static unsigned long lastTelemetry = 0;
  if (millis() - lastTelemetry >= 5000) {
    lastTelemetry = millis();

    if (mqtt.connected()) {
      StaticJsonDocument<192> doc;
      doc["puzzle"]    = PUZZLE_ID;
      doc["state"]     = stateToString(state);
      doc["uptime"]    = millis() / 1000;
      doc["heap_free"] = ESP.getFreeHeap();  /* wolna pamiec RAM w bajtach - jezeli ta wartosc maleje z czasem, mamy wyciek pamieci */
      doc["temp_c"]    = temperatureRead();  /* temperatura wewnetrzna ukladu ESP32, NIE otoczenia - moze byc 20-30°C powyzej temp. pokojowej
                                               UWAGA: funkcja dostepna w Arduino Core dla ESP32 v1/v2; w v3 API sie zmienilo */

      char buffer[192];
      serializeJson(doc, buffer, sizeof(buffer));
      mqtt.publish(topicTelemetry.c_str(), buffer);
    }
  }
}
