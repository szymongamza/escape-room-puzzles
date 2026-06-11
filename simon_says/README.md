# Simon Says — ESP32 Puzzle

Zagadka escape room dla systemu "Chata Tajemnic". Gracz musi powtórzyć losową sekwencję świetlną na 6 podświetlanych przyciskach. Za każdą zaliczoną rundę sekwencja rośnie o jeden element. Błąd lub timeout generuje nowy wzorzec i zaczyna od rundy 1.

## Wymagane biblioteki

Zainstaluj przez **Arduino Library Manager**:

| Biblioteka | Wersja |
|---|---|
| FastLED | ≥ 3.6 |
| PubSubClient | ≥ 2.8 |
| ArduinoJson | ≥ 7.0 |

## Schemat podłączenia

```
ESP32                        Peryferia
─────────────────────────────────────────────────────

GPIO  5  ──────────────────► WS2812B DATA IN
                              (pasek 197 LED, 5V zasilanie osobne)

GPIO 32  ── [BTN 0] ── GND   Przycisk 0 — czerwony
GPIO 33  ── [BTN 1] ── GND   Przycisk 1 — zielony
GPIO 25  ── [BTN 2] ── GND   Przycisk 2 — niebieski
GPIO 26  ── [BTN 3] ── GND   Przycisk 3 — żółty
GPIO 27  ── [BTN 4] ── GND   Przycisk 4 — pomarańczowy
GPIO 13  ── [BTN 5] ── GND   Przycisk 5 — fioletowy

3V3      ──────────────────── VCC przycisków (nie wymagane — INPUT_PULLUP)
GND      ──────────────────── GND wspólny
```

> Przyciski łączą pin GPIO bezpośrednio do GND. Wewnętrzny pull-up ESP32 (INPUT_PULLUP) jest włączony — nie potrzeba zewnętrznych rezystorów.

> Pasek WS2812B wymaga **osobnego zasilania 5V**. Masę zasilacza należy połączyć z GND ESP32. Rezystor 330–470 Ω na linii DATA jest zalecany.

## Rozkład LED

Jeden ciągły pasek WS2812B, 197 diod:

| Przycisk | Kolor | LED od | LED do | Liczba |
|---|---|---|---|---|
| 0 | Czerwony | 0 | 25 | 26 |
| 1 | Zielony | 26 | 61 | 36 |
| 2 | Niebieski | 62 | 97 | 36 |
| 3 | Żółty | 98 | 133 | 36 |
| 4 | Pomarańczowy | 134 | 169 | 36 |
| 5 | Fioletowy | 170 | 196 | 27 |

## Konfiguracja (plik `simon_says.ino`)

```cpp
// Sieć i MQTT
const char* WIFI_SSID = "...";
const char* WIFI_PASS = "...";
const char* MQTT_HOST = "192.168.2.100";
const char* PUZZLE_ID = "simon-says";   // unikalna nazwa zagadki

// Parametry gry
#define REQUIRED_WINS     6     // ile rund do wygranej
#define SHOW_ON_MS        600   // czas świecenia przycisku podczas wzorca
#define SHOW_OFF_MS       250   // przerwa między przyciskami we wzorcu
#define INPUT_TIMEOUT_MS  5000  // czas na każde wciśnięcie przez gracza
#define LED_BRIGHTNESS    150   // jasność 0–255
```

## Protokół MQTT

Tematy budowane automatycznie z `PUZZLE_ID`:

| Temat | Kierunek | Opis |
|---|---|---|
| `chata_tajemnic/{id}/cmd` | Server → ESP32 | Komendy sterujące |
| `chata_tajemnic/{id}/status` | ESP32 → Server | Zmiana stanu (retained) |
| `chata_tajemnic/{id}/telemetry` | ESP32 → Server | Heartbeat co 5 s |
| `chata_tajemnic/{id}/logs` | ESP32 → Server | Logi diagnostyczne |
| `chata_tajemnic/{id}/debug` | ESP32 → Server | Snapshot diagnostyczny na żądanie |

### Komendy (`/cmd`)

```json
{"cmd": "START"}        // losuje wzorzec i uruchamia grę
{"cmd": "RESET"}        // przerywa grę, gasi LED, wraca do IDLE
{"cmd": "FORCE_SOLVE"}  // natychmiastowe rozwiązanie (animacja tęczy → SOLVED)
{"cmd": "DEBUG"}        // publikuje jednorazowy snapshot do /debug
```

### Status (`/status`)

Wiadomość retained — dashboard zawsze dostaje aktualny stan przy połączeniu.

```json
{"puzzle": "simon-says", "status": "RUNNING", "level": 3}
```

### Telemetria (`/telemetry`, co 5 s)

```json
{
  "puzzle": "simon-says",
  "state": "RUNNING",
  "phase": "PLAYER_INPUT",
  "level": 3,
  "uptime": 342,
  "heap_free": 234120,
  "rssi": -62,
  "temp_c": 53.2
}
```

### Debug snapshot (`/debug`, na żądanie)

```json
{
  "puzzle": "simon-says",
  "phase": "PLAYER_INPUT",
  "level": 3,
  "input_index": 1,
  "pattern": [2, 0, 4, 1, 3, 5],
  "buttons": [false, false, true, false, false, false],
  "rssi": -62,
  "heap_free": 234120,
  "uptime": 342
}
```

`pattern` — pełny losowy wzorzec na bieżącą grę (indeksy przycisków 0–5).  
`buttons` — aktualny stan fizyczny pinów (`true` = wciśnięty).  
`input_index` — który element wzorca gracz wpisuje teraz.

## Maszyna stanów

```
         START
IDLE ──────────────► RUNNING
 ▲                     │
 │  RESET               │  gracz zalicza 6 rund
 │◄──────────────────   ▼
 │                   SOLVED
 │
 │   Podczas RUNNING:
 │
 │   SHOW_SEQUENCE → PLAYER_INPUT → (poprawnie) → FEEDBACK → SHOW_SEQUENCE (level+1)
 │                        │
 │                        └─ (błąd / timeout) → FAIL_ANIM → nowy wzorzec, level=1
 │                                                               │
 └───────────────────────────────────────────────────────────────┘
```

## Sygnały wizualne

| Sytuacja | Animacja LED |
|---|---|
| Odtwarzanie wzorca | Przyciski świecą kolejno swoim kolorem |
| Poprawne wciśnięcie | Przycisk świeci 300 ms, gaśnie |
| Błąd / timeout | Wszystkie czerwone przez ~900 ms |
| Runda zaliczona | Wszystkie zielone przez ~700 ms |
| Wygrana | Tęcza przez 3 s → stan SOLVED |
