#pragma once

#include <Arduino.h>

// Kleiner Ringpuffer fuer Ereignisse (WLAN, OTA, Kessel-Verbindung). Liegt im
// RAM; nur bei Neustarts/WLAN-Stoerungen wird er gesichert (save()), sonst kein
// Flash-Verschleiss. Jede
// Zeile geht zusaetzlich auf die USB-Konsole. Download: GET /log.txt.
namespace Log {
// Laufzeit seit Programmstart. millis() allein taugt dafuer nicht: der
// Systemtimer des S2 laeuft ueber Software-/Watchdog-Resets (OTA, Neustart
// per Weboberflaeche) weiter und beginnt nur beim Einschalten bei 0.
void markBoot();
unsigned long uptimeMs();
void add(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Alle Zeilen, aelteste zuerst, je mit Laufzeit-Stempel.
String text();
// Sicherung fuer die Fehlersuche nach einem Neustart (auch Strom aus): schreibt
// den Ringpuffer nach /log-save.txt (LittleFS). Aufgerufen vor geplanten
// Neustarts und bei WLAN-Stoerungen; ohne force hoechstens alle 10 min.
void save(const char* why, bool force = false);
// In setup() nach LittleFS.begin(): /log-save.txt -> /log-prev.txt (= Log des
// vorigen Laufs, GET /log-prev.txt).
void rotateSaved();
String previousText();
}  // namespace Log
