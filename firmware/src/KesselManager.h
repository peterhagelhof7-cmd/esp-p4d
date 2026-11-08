#pragma once

#include <Arduino.h>
#include <esp_heap_caps.h>

#include <mutex>
#include <vector>

#include "P4Com.h"

// Fragt die Heizung zyklisch ueber COM1 ab - pro loop()-Aufruf hoechstens EINE
// Transaktion (max. ca. 2 s), damit Watchdog und Netz nicht leiden:
//  - ohne Verbindung: alle 10 s cmdCheck; danach Version + Werte-Katalog
//    (0x31/0x32: welche Werte der Kessel kennt, mit Name/Einheit/Faktor)
//  - Zustand (0x51) alle 10 s, Fehlerpuffer (0x47/0x48) alle 5 min (ganz
//    gelesen, die 20 neuesten bleiben, neueste zuerst)
//  - dazwischen reihum alle Katalog-Werte (0x30), real = roh / Faktor
//  - 3 Fehlschlaege in Folge -> "keine Verbindung", Werte gelten als veraltet
// Die Weboberflaeche liest ueber die *Json()-Funktionen (mit Mutex).
class KesselManager {
 public:
  explicit KesselManager(P4Com& p4) : _p4(p4) {}

  void begin();
  void loop();
  void requestRescan() { _rescanRequested = true; }

  bool connected() const { return _connected; }

  // Teil von /api/status
  String statusJson();
  // Alle Werte; selected = Adressen fuer die Zusammenfassung (Haekchen).
  String valuesJson(const std::vector<uint16_t>& selected);
  // Fuer home-central: nur ausgewaehlte Werte (leer = alle), ts = Unix-Zeit oder 0.
  String summaryJson(const std::vector<uint16_t>& selected, const String& name, time_t ts);

  // Kesselmenue (nur lesen): auf Anforderung Menuebaum (0x37/0x38) und danach
  // die Einstellungen (0x55) bzw. Ein-/Ausgaenge (0x44-0x46) einlesen. Laeuft
  // abwechselnd mit der normalen Werte-Abfrage. Ergebnis bleibt bis zum Neustart.
  // false = laeuft schon / keine Verbindung / zu wenig Speicher (Grund in reason).
  // gapMs = Ruhepause vor jeder Menue-Anfrage (Standard 0, Versuchsoption)
  // spacer = Zwischenabfrage vor jedem Next (1 = Check, Standard; 0 aus, 2 Wert), siehe KesselMenu.cpp
  bool requestMenuScan(String& reason, uint16_t gapMs = 0, uint8_t spacer = 1);
  String menuStatusJson();
  String menuChildrenJson(uint16_t parent);     // Eintraege unter parent + Pfad
  String menuFindJson(const String& query);     // Suche im Titel (max. 150)
  String menuCsv();                             // alles als CSV (Semikolon)

  struct MenuEntry {
    uint16_t parent = 0, child = 0, address = 0;
    int16_t value = 0, min = 0, max = 0, def = 0;
    uint8_t type = 0;
    uint8_t got = 0;          // 0 = nichts gelesen, 1 = Parameter, 2 = Ein-/Ausgang, 3 = Kessel kennt Adresse nicht
    uint8_t digits = 0, factor = 1;
    uint8_t ioMode = 0, ioState = 0;
    char unit[6] = "";
    char title[80] = "";
  };

 private:
  struct Value {
    P4Com::ValueSpec spec;
    int16_t raw = 0;
    bool valid = false;
    unsigned long readMs = 0;
  };

  P4Com& _p4;
  std::mutex _mu;

  bool _connected = false;
  uint8_t _failures = 0;
  uint32_t _polls = 0;
  uint32_t _errorsCount = 0;
  unsigned long _lastOkMs = 0;
  char _version[24] = "";

  uint8_t _mode = 0, _state = 0;
  char _modeText[40] = "";
  char _stateText[64] = "";
  unsigned long _stateMs = 0;

  std::vector<P4Com::ErrorInfo> _errors, _errorsNew;
  bool _errorsLoading = false;
  unsigned long _errorsMs = 0;
  uint16_t _errorReads = 0;  // Eintraege im laufenden Durchgang

  std::vector<Value> _values, _valuesNew;  // _valuesNew = Katalog im Aufbau
  enum CatalogState { catNone, catLoading, catReady } _catalog = catNone;
  bool _rescanRequested = false;
  size_t _nextValue = 0;
  // Vitalwerte COM1: Dauer und Fehler der letzten vollstaendigen Werte-Runde
  unsigned long _roundStartMs = 0, _roundMs = 0;
  uint32_t _roundPolls = 0, _roundErrors = 0, _lastRoundPolls = 0, _lastRoundErrors = 0;

  unsigned long _lastCheckMs = 0;

  // Kesselmenue: Eintraege im PSRAM (bis 4000 x 106 B)
  template <class T>
  struct PsAlloc {
    using value_type = T;
    PsAlloc() = default;
    template <class U>
    PsAlloc(const PsAlloc<U>&) {}
    // vor dem Einlesen wird einmal fuer alle Eintraege reserviert (Platz geprueft)
    T* allocate(size_t n) {
      void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!p) p = malloc(n * sizeof(T));
      if (!p) abort();
      return static_cast<T*>(p);
    }
    void deallocate(T* p, size_t) { free(p); }
    template <class U>
    bool operator==(const PsAlloc<U>&) const { return true; }
    template <class U>
    bool operator!=(const PsAlloc<U>&) const { return false; }
  };
  using MenuList = std::vector<MenuEntry, PsAlloc<MenuEntry>>;
  MenuList _menu, _menuNew;
  enum MenuPhase { menuIdle, menuItems, menuParams } _menuPhase = menuIdle;
  volatile bool _menuRequested = false;
  bool _menuTurn = false;
  uint16_t _menuReads = 0;
  size_t _menuNext = 0;
  uint32_t _menuFailures = 0;
  uint16_t _menuGapMs = 0;
  uint8_t _menuSpacer = 1;
  uint16_t _menuSame = 0;
  unsigned long _menuStartMs = 0, _menuDoneMs = 0, _menuTookMs = 0;
  String _menuNote;

  void startMenuScan();
  void stepMenu();
  void finishMenu(bool ok, const char* note);
  static bool menuNeedsParameter(uint8_t type);
  static uint8_t menuIoCommand(uint8_t type);
  static const char* menuTypeName(uint8_t type);
  // Wert als Text + Einheit (unit zeigt ggf. in _values -> _mu gehalten)
  void menuValueText(const MenuEntry& e, char* buf, size_t size, const char*& unit);
  void appendMenuValue(String& out, const MenuEntry& e);   // _mu gehalten
  void appendMenuEntry(String& out, size_t i);              // _mu gehalten
  String menuPath(uint16_t parent);                          // _mu gehalten
  int findGroup(uint16_t child) const;                       // _mu gehalten

  void result(bool ok);
  bool stepCatalog();
  bool stepErrors();
  bool stepValue();
  const P4Com::ErrorInfo* activeError() const;  // _mu muss gehalten sein
  static bool sensorMissing(const Value& v);
  static void appendNumber(String& out, const Value& v);
  static void appendEscaped(String& out, const char* s);
};
