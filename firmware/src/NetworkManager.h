#pragma once

#include <Arduino.h>
#include <DNSServer.h>
#include <WiFi.h>

#include "ConfigManager.h"

// WLAN-only (der S2 hat kein LAN). Ablauf:
//  - kein WLAN gespeichert -> sofort Einrichtungs-Access-Point "esp-p4d-setup"
//    (WPA2, Passwort "esp-p4d-setup", http://192.168.4.1; Captive-Portal: jede
//    Adresse fuehrt auf die Weboberflaeche)
//  - WLAN gespeichert -> verbinden; klappt das 5 min lang nicht, kommt der
//    Access-Point zusaetzlich dazu. Der Client versucht es alle 60 s erneut,
//    aber nur solange niemand am Access-Point haengt (ein Verbindungsversuch
//    wechselt den Kanal und wuerde ihn trennen).
//  - steht die Verbindung 30 s stabil, geht der Access-Point wieder aus.
//  - 0.4.8: Verbinden mit dem staerksten Access-Point (alle Kanaele, nach Signal);
//    bei Signal < -75 dBm alle 15 min Suche, ein anderer Access-Point desselben
//    WLANs mit >= 10 dB mehr wird gezielt angesteuert (Roaming).
//  - 0.4.8: Durchgangspruefung: alle 2 min Ping zum Router (nur wenn er in
//    diesem Lauf schon einmal geantwortet hat). 3 Fehlschlaege -> neu verbinden;
//    15 min ohne Durchgang oder 60 min ohne WLAN -> Neustart (restartWanted()).
// Hostname/mDNS aus dem Systemnamen: http://esp-p4d.local
// Feste IP (Mechanik wie esp-meshcore-gateway E40): bekannte Adresse wird beim
// Start sofort gesetzt; eine NEUE erst nach DHCP-Anmeldung, Belegt-Pruefung
// (ARP+Ping), Umschalten und Router-Pruefung - sonst zurueck auf DHCP.
class NetworkManager {
 public:
  explicit NetworkManager(ConfigManager& config) : _config(config) {}

  void begin();
  void loop();

  // Neues WLAN speichern und verbinden (aus loop() heraus, nicht im HTTP-Task).
  void requestConnect(const String& ssid, const String& psk);

  bool isConnected() const { return WiFi.status() == WL_CONNECTED; }
  bool isApActive() const { return _apActive; }
  bool staticActive() const { return _staticActive; }
  String ipNote() const;
  String apSsid() const { return _apSsid; }
  String hostname() const { return _hostname; }
  // Vitalwerte: Verbindungsabbrueche seit Start, Sekunden seit der letzten Verbindung (-1 = getrennt)
  uint32_t reconnects() const { return _reconnects; }
  long connectedForSec() const { return _wasConnected ? (long)((millis() - _connectedSinceMs) / 1000) : -1; }
  uint32_t roams() const { return _roams; }
  uint32_t gwResets() const { return _gwResets; }
  int lastDisconnectReason() const { return _lastDiscReason; }
  // Router-Ping: -1 = noch nie geprueft/kein Ping moeglich, sonst Fehlschlaege in Folge
  int gwFails() const { return _gwPingWorks ? _gwFails : -1; }

  // Waehrend eines OTA-Uploads: kein Roaming, kein Neuverbinden, kein Neustart.
  void setHold(bool hold) { _hold = hold; }
  // Grund, falls der NetworkManager einen Neustart fuer noetig haelt (sonst nullptr).
  const char* restartWanted() const { return _restartWhy; }
  // Sendeleistung aus der Konfiguration sofort anwenden.
  void applyTxPower();

  // Leitet aus dem Systemnamen einen DNS-/mDNS-tauglichen Hostnamen ab (a-z/0-9/-).
  static String sanitizeHostname(const String& name);

  static const IPAddress kApIp;

 private:
  ConfigManager& _config;
  DNSServer _dns;
  String _hostname;
  String _apSsid;
  bool _apActive = false;
  bool _mdnsStarted = false;
  bool _wasConnected = false;
  unsigned long _connectStartMs = 0;
  unsigned long _connectedSinceMs = 0;
  unsigned long _lastRetryMs = 0;
  uint32_t _reconnects = 0;
  bool _everConnected = false;

  bool _connectRequested = false;
  String _newSsid;
  String _newPsk;

  enum class IpPhase : uint8_t { NONE, WAIT_DHCP, CHECK_ADDR, SETTLE, CHECK_GW };
  IpPhase _ipPhase = IpPhase::NONE;
  unsigned long _ipPhaseMs = 0;
  bool _staticActive = false;
  char _ipNote[112] = "";
  mutable portMUX_TYPE _noteMux = portMUX_INITIALIZER_UNLOCKED;
  void setIpNote(const String& n);
  void applyStaticIp();
  void useDhcp();
  void ipCheckLoop(unsigned long now);

  void startAp();
  void stopAp();
  void startStation();

  // Roaming / Durchgang / Neustart (0.4.8)
  volatile int _lastDiscReason = 0;
  bool _eventHooked = false;
  bool _hold = false;
  const char* _restartWhy = nullptr;
  unsigned long _lastRoamCheckMs = 0;
  bool _roamScan = false;
  unsigned long _roamScanStartMs = 0;
  bool _bssidPinned = false;
  uint32_t _roams = 0;
  unsigned long _lastGwCheckMs = 0;
  bool _gwPingWorks = false;
  uint8_t _gwFails = 0;
  unsigned long _gwBadSinceMs = 0;  // 0 = Durchgang ok
  uint32_t _gwResets = 0;
  void roamLoop(unsigned long now);
  void gwLoop(unsigned long now);
  void reconnectNow(const char* why);
};
