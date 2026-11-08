// ***************************************************************************
// ESP-P4d - Fröling P4 / Lambdatronic S3200 COM1-Service-Protokoll
//
// Read-only-Teilmenge, portiert aus horchi/linux-p4d (p4io.c/service.h/
// lib/common.c) - siehe ../../docs/protokoll.md. Weil aus GPL-2.0-Code abgeleitet, steht
// dieses Modul (und damit die Firmware) unter der GPL-2.0 (wie linux-p4d).
//
// Protokoll kompakt: 57600 8N1, Frame = id(2)=0x02FD + size(2,BE) + command(1)
// + payload + crc(1). id roh (Sync), Rest byte-gestufft; CRC = XOR ueber
// header+payload (unmaskiert). Synchron: Request senden -> Antwort lesen.
// ***************************************************************************
#pragma once

#include <Arduino.h>

class P4Com {
 public:
  static const uint16_t kCommId = 0x02FD;   // Rahmen-Startkennung / commId
  static const uint32_t kBaud   = 57600;    // COM1: 57600 8N1

  enum Command : uint8_t {
    cmdCheck             = 0x22,   // Verbindung pruefen
    cmdGetValue          = 0x30,   // aktuellen Wert (per Adresse) lesen
    cmdGetValueListFirst = 0x31,   // Werte-Katalog (ValueSpec), erster Eintrag
    cmdGetValueListNext  = 0x32,   // ... naechster Eintrag
    cmdGetMenuListFirst  = 0x37,   // Menuebaum, erster Eintrag
    cmdGetMenuListNext   = 0x38,   // ... naechster Eintrag
    cmdGetVersion        = 0x41,   // SW-Version + Zeit/Datum
    cmdGetDigOut         = 0x44,   // digitaler Ausgang (Pumpe an/aus) lesen
    cmdGetAnlOut         = 0x45,   // analoger Ausgang (Pumpe/Mischer %) lesen
    cmdGetDigIn          = 0x46,   // digitaler Eingang lesen
    cmdGetErrorFirst     = 0x47,   // Fehlerpuffer, erster Eintrag
    cmdGetErrorNext      = 0x48,   // ... naechster Eintrag
    cmdGetState          = 0x51,   // Kesselzustand
    cmdGetParameter      = 0x55,   // Einstellung (Parameter) lesen
    // Bewusst NICHT umgesetzt (nur lesen): SetParameter 0x39, SetTimes 0x50,
    // SetDateTime 0x54, SetDigOut/AnlOut/DigIn 0x58-0x5A, SetForce 0x7E.
  };

  // Menue-Typen (service.h MenuStructType, Auswahl)
  enum MenuType : uint8_t {
    mstMesswert = 0x03, mstMesswert1 = 0x46,
    mstPar = 0x07, mstParDig = 0x08, mstParZeit = 0x0a, mstParWeekday = 0x0b,
    mstParSet = 0x32, mstParSet1 = 0x39, mstParSet2 = 0x40, mstWorkMode = 0x2f,
    mstDigOut = 0x11, mstAnlOut = 0x12, mstDigIn = 0x13, mstFirmware = 0x16,
  };

  // Ein Eintrag des Menuebaums (p4io.c getMenuItem). Baum: Eintraege mit
  // parent == X haengen unter dem Eintrag mit child == X; Wurzel parent 1.
  struct MenuItem {
    uint8_t type = 0;
    uint16_t parent = 0;
    uint16_t child = 0;
    uint16_t address = 0;
    char description[44] = "";
  };

  // Einstellung (p4io.c getParameter). Anzeige: value / factor mit digits
  // Nachkommastellen; min/max/def wie bei linux-p4d unskaliert.
  struct Parameter {
    uint16_t address = 0;
    char unit[8] = "";
    uint8_t digits = 0;
    uint8_t factor = 1;
    int16_t value = 0, min = 0, max = 0, def = 0;
  };

  enum ParResult { parOk, parNone, parFail };  // parNone = Kessel kennt die Adresse nicht

  // Ein Eintrag des Werte-Katalogs (p4io.c getValueSpec). Texte als UTF-8.
  struct ValueSpec {
    uint16_t address = 0;
    uint16_t factor = 1;
    uint16_t type = 0;
    char unit[8] = "";
    char description[48] = "";
  };

  struct ErrorInfo {
    uint16_t number = 0;
    uint8_t info = 0;
    uint8_t state = 0;     // 1 = gekommen, 2 = quittiert, 4 = gegangen (am Kessel gesehen: 1/2/4)
    char time[20] = "";    // "TT.MM.JJ hh:mm:ss" wie vom Kessel geliefert
    uint32_t sortKey = 0;  // Zeitpunkt als Zahl (Sekunden seit 2000, grob) zum Sortieren
    char text[48] = "";
  };

  enum ListResult { listOk, listEnd, listSkip, listFail };

  // Mitschnitt jedes Rahmens fuer die Webkonsole: tx = gesendet, raw = Bytes so
  // wie auf der Leitung (mit Byte-Stuffing), ok = Antwort gueltig (bei rx).
  typedef void (*TrafficHook)(bool tx, uint8_t command, const uint8_t* raw, int len, bool ok);
  void setTrafficHook(TrafficHook hook) { _hook = hook; }

  // rxPin = MAX3232 R1OUT (Kessel-TX), txPin -> MAX3232 T1IN (Kessel-RX).
  P4Com(HardwareSerial& serial, int8_t rxPin, int8_t txPin)
      : _s(serial), _rx(rxPin), _tx(txPin) {}

  void begin();

  bool check();                                // gueltige Antwort auf cmdCheck?
  bool getVersion(char* out, size_t outSize);  // -> "xx.xx.xx.xx"

  // Einzelwert lesen (roh, signed 16-bit; real = value / factor aus dem Katalog).
  bool getValue(uint16_t address, int16_t& value);

  // Betriebsart + Zustand ("Automatik" / "Heizen") samt Codes.
  bool getState(uint8_t& mode, uint8_t& state, char* modeText, size_t modeSize, char* stateText, size_t stateSize);

  ListResult getValueSpec(bool first, ValueSpec& v);
  ListResult getError(bool first, ErrorInfo& e);
  ListResult getMenuItem(bool first, MenuItem& m);
  ParResult getParameter(uint16_t address, Parameter& p);
  // command = cmdGetDigOut/cmdGetAnlOut/cmdGetDigIn; mode/state wie vom Kessel
  bool getIo(uint8_t command, uint16_t address, uint8_t& mode, uint8_t& state);

 private:
  HardwareSerial& _s;
  int8_t _rx;
  int8_t _tx;
  TrafficHook _hook = nullptr;

  // Rohbytes der laufenden Antwort fuer den Mitschnitt
  uint8_t _rxRaw[160];
  int _rxRawLen = 0;

  static uint8_t crc(const uint8_t* data, int size);

  bool readRaw(uint8_t& b, uint32_t timeoutMs);
  bool readByteDecoded(uint8_t& v, uint32_t timeoutMs);
  bool sendFrame(uint8_t command, const uint8_t* payload, int payloadLen);

  // Sendet command+payload, liest Antwort-Header (id muss 0x02FD sein) + die
  // 'size' dekodierten Nutzbytes (payload inkl. CRC) nach resp und prueft die CRC.
  bool transact(uint8_t command, const uint8_t* payload, int payloadLen,
                uint8_t* resp, int respMax, int& respLen, uint32_t timeoutMs = 2000);
  bool transactInner(uint8_t command, const uint8_t* payload, int payloadLen,
                     uint8_t* resp, int respMax, int& respLen, uint32_t timeoutMs);

 public:
  // Kessel-Texte sind ISO-8859-1; Steuerzeichen 0x01-0x03 entfallen (p4io.c readText).
  static void latin1ToUtf8(const uint8_t* in, int len, char* out, size_t outSize);
};
