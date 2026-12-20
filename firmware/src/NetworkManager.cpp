#include "NetworkManager.h"

#include <ESPmDNS.h>

#include "Log.h"
#include "NetCheck.h"

namespace {
// Wie in der sensormeter-Familie/ESP-Anwesenheit: eigener Access-Point mit festem
// Namen/Passwort unter 192.168.4.1, erst nach 5 min ohne WLAN (ein kurzer
// Router-Neustart soll ihn nicht ausloesen).
constexpr const char* kApSsid = "esp-p4d-setup";
constexpr const char* kApPsk = "esp-p4d-setup";
constexpr unsigned long kApAfterMs = 5UL * 60UL * 1000UL;  // so lange ohne Verbindung -> Access-Point dazu
constexpr unsigned long kRetryEveryMs = 60000;    // erneuter Verbindungsversuch bei aktivem AP
constexpr unsigned long kApOffAfterMs = 30000;    // so lange stabil verbunden -> Access-Point aus

// Roaming: nur bei schwachem Signal suchen, nur deutlich besseren nehmen.
constexpr unsigned long kRoamEveryMs = 15UL * 60UL * 1000UL;
constexpr int kRoamBelowDbm = -75;
constexpr int kRoamBetterDb = 10;
constexpr unsigned long kRoamScanTimeoutMs = 20000;
constexpr unsigned long kUnpinAfterMs = 30000;     // gezielter Access-Point weg -> wieder frei waehlen
// Durchgang: Ping zum Router.
constexpr unsigned long kGwEveryMs = 2UL * 60UL * 1000UL;
constexpr uint8_t kGwFailsReconnect = 3;
constexpr unsigned long kGwRestartAfterMs = 15UL * 60UL * 1000UL;
constexpr unsigned long kNoWlanRestartMs = 60UL * 60UL * 1000UL;

// Wemos S2 Mini: bei voller Sendeleistung (19,5 dBm) war der Access-Point fuer
// andere Geraete unsichtbar (bekanntes Antennen-/Versorgungsproblem dieser
// Mini-Boards); mit 8,5 dBm sofort sichtbar (-50 dBm am PC daneben). Der
// Access-Point bleibt deshalb immer bei 8,5 dBm; als Client gilt der Wert aus
// den Einstellungen (Default ebenfalls 8,5 dBm). Muss nach jedem Moduswechsel
// neu gesetzt werden.
constexpr int kApTxPower = 34;

// Router-Ping in einem eigenen kurzlebigen Task (net_check::ping blockiert ~1,5 s).
enum : int { PING_IDLE = 0, PING_RUNNING, PING_OK, PING_FAIL };
volatile int g_pingState = PING_IDLE;
char g_pingHost[16];

void pingTask(void*) {
  uint32_t rtt = 0;
  char ip[16], err[48];
  bool ok = net_check::ping(g_pingHost, rtt, ip, sizeof(ip), err, sizeof(err));
  g_pingState = ok ? PING_OK : PING_FAIL;
  vTaskDelete(nullptr);
}

bool startPing(IPAddress host) {
  if (g_pingState == PING_RUNNING) return false;
  strlcpy(g_pingHost, host.toString().c_str(), sizeof(g_pingHost));
  g_pingState = PING_RUNNING;
  if (xTaskCreatePinnedToCore(pingTask, "gwping", 4096, nullptr, 1, nullptr, 0) != pdPASS) {
    g_pingState = PING_IDLE;
    return false;
  }
  return true;
}
}  // namespace

void NetworkManager::applyTxPower() {
  int q = _apActive ? kApTxPower : _config.getConfig().txPower;
  WiFi.setTxPower((wifi_power_t)q);
}

const IPAddress NetworkManager::kApIp(192, 168, 4, 1);

String NetworkManager::sanitizeHostname(const String& name) {
  String out;
  for (size_t i = 0; i < name.length() && out.length() < 32; i++) {
    char c = tolower(name[i]);
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      out += c;
    } else if (out.length() && out[out.length() - 1] != '-') {
      out += '-';
    }
  }
  while (out.endsWith("-")) out.remove(out.length() - 1);
  return out.length() ? out : String("esp-p4d");
}

void NetworkManager::begin() {
  _hostname = sanitizeHostname(_config.getConfig().systemName);
  _apSsid = kApSsid;

  WiFi.persistent(false);  // Zugangsdaten liegen in config.json, nicht im WLAN-NVS
  WiFi.setHostname(_hostname.c_str());
  WiFi.setSleep(false);    // Erfahrung sensormeter-wlan: Modem-Sleep macht die Weboberflaeche traege/instabil
  WiFi.setAutoReconnect(true);
  // Staerksten Access-Point des WLANs nehmen: alle Kanaele absuchen, nach Signal
  // sortieren (Default war die schnelle Suche = erster gefundener Access-Point).
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  if (!_eventHooked) {
    _eventHooked = true;
    WiFi.onEvent([this](arduino_event_id_t, arduino_event_info_t info) {
      _lastDiscReason = info.wifi_sta_disconnected.reason;
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  }

  if (_config.getConfig().wlanSsid.length()) {
    startStation();
  } else {
    Log::add("Kein WLAN eingerichtet - starte Einrichtungs-Access-Point");
    WiFi.mode(WIFI_AP);
    startAp();
  }
}

String NetworkManager::ipNote() const {
  char buf[sizeof(_ipNote)];
  portENTER_CRITICAL(&_noteMux);
  memcpy(buf, _ipNote, sizeof(buf));
  portEXIT_CRITICAL(&_noteMux);
  return String(buf);
}

void NetworkManager::setIpNote(const String& n) {
  char buf[sizeof(_ipNote)];
  strlcpy(buf, n.c_str(), sizeof(buf));
  portENTER_CRITICAL(&_noteMux);
  memcpy(_ipNote, buf, sizeof(buf));
  portEXIT_CRITICAL(&_noteMux);
}

void NetworkManager::applyStaticIp() {
  const DeviceConfig& s = _config.getConfig();
  IPAddress ip, mask, gw, dns1, dns2;
  ip.fromString(s.ipAddr);
  mask.fromString(s.ipMask);
  gw.fromString(s.ipGw);
  if (!s.ipDns1.length() || !dns1.fromString(s.ipDns1)) dns1 = gw;  // Router als DNS
  if (!s.ipDns2.length() || !dns2.fromString(s.ipDns2)) dns2 = IPAddress(0, 0, 0, 0);
  _staticActive = WiFi.config(ip, gw, mask, dns1, dns2);
  Log::add("Feste IP %s/%s, Router %s %s", s.ipAddr.c_str(), s.ipMask.c_str(), s.ipGw.c_str(),
           _staticActive ? "gesetzt" : "FEHLER");
}

void NetworkManager::useDhcp() {
  WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));  // 0 = DHCP
  _staticActive = false;
}

// Neue feste IP: erst per DHCP im Netz, dann Adresse pruefen (ARP+Ping),
// umschalten, Router pruefen. Belegt oder Router unerreichbar -> DHCP bleibt
// und die feste IP wird verworfen (Grund im Ereignis-Log und in den Einstellungen).
void NetworkManager::ipCheckLoop(unsigned long now) {
  DeviceConfig s = _config.getConfig();
  char detail[48];
  String err;
  switch (_ipPhase) {
    case IpPhase::NONE:
      return;
    case IpPhase::WAIT_DHCP: {
      IPAddress ip;
      ip.fromString(s.ipAddr);
      if (!net_check::probe(ip)) return;  // andere Pruefung laeuft noch
      Log::add("Feste IP %s: pruefe, ob die Adresse frei ist (aktuell DHCP %s)", s.ipAddr.c_str(),
               WiFi.localIP().toString().c_str());
      _ipPhase = IpPhase::CHECK_ADDR;
      return;
    }
    case IpPhase::CHECK_ADDR: {
      net_check::State st = net_check::result(detail, sizeof(detail));
      if (st == net_check::State::RUNNING) return;
      if (st == net_check::State::PRESENT) {
        String note = "Feste IP " + s.ipAddr + " ist belegt (" + detail + "), DHCP bleibt aktiv";
        Log::add("%s", note.c_str());
        setIpNote(note);
        ConfigManager::applyIp(s, "", "", "", "", "", err);  // auf DHCP zurueck
        _config.setConfig(s);
        _ipPhase = IpPhase::NONE;
        return;
      }
      if (st == net_check::State::UNCHECKABLE) {
        Log::add("Feste IP %s: Belegung nicht pruefbar (%s), setze trotzdem", s.ipAddr.c_str(), detail);
      }
      applyStaticIp();
      _ipPhase = IpPhase::SETTLE;
      _ipPhaseMs = now;
      return;
    }
    case IpPhase::SETTLE: {
      if (now - _ipPhaseMs < 3000) return;
      IPAddress gw;
      gw.fromString(s.ipGw);
      if (!net_check::probe(gw)) return;
      _ipPhase = IpPhase::CHECK_GW;
      return;
    }
    case IpPhase::CHECK_GW: {
      net_check::State st = net_check::result(detail, sizeof(detail));
      if (st == net_check::State::RUNNING) return;
      if (st == net_check::State::PRESENT && _staticActive) {
        String note = "Feste IP " + s.ipAddr + " aktiv, Router " + s.ipGw + " erreichbar";
        Log::add("%s", note.c_str());
        setIpNote(note);
        s.ipPendingCheck = false;
        _config.setConfig(s);
      } else {
        String note = "Feste IP " + s.ipAddr + ": Router " + s.ipGw + " nicht erreichbar (" + detail +
                      "), zurueck auf DHCP";
        Log::add("%s", note.c_str());
        setIpNote(note);
        useDhcp();
        ConfigManager::applyIp(s, "", "", "", "", "", err);
        _config.setConfig(s);
      }
      _ipPhase = IpPhase::NONE;
      return;
    }
  }
}

void NetworkManager::startStation() {
  const DeviceConfig& c = _config.getConfig();
  WiFi.mode(_apActive ? WIFI_AP_STA : WIFI_STA);
  applyTxPower();
  if (c.staticIp() && !c.ipPendingCheck) {
    applyStaticIp();  // bekannte Adresse: sofort
    _ipPhase = IpPhase::NONE;
  } else {
    useDhcp();
    _ipPhase = c.staticIp() ? IpPhase::WAIT_DHCP : IpPhase::NONE;
    if (c.staticIp()) setIpNote("Neue feste IP " + c.ipAddr + " wird nach der DHCP-Anmeldung geprueft");
  }
  WiFi.begin(c.wlanSsid.c_str(), c.wlanPsk.c_str());
  _bssidPinned = false;
  _connectStartMs = _lastRetryMs = millis();
  Log::add("WLAN: verbinde mit \"%s\" ...", c.wlanSsid.c_str());
}

void NetworkManager::startAp() {
  if (_apActive) return;
  if (WiFi.getMode() == WIFI_STA) WiFi.mode(WIFI_AP_STA);
  bool ok = WiFi.softAP(_apSsid.c_str(), kApPsk);
  WiFi.softAPConfig(kApIp, kApIp, IPAddress(255, 255, 255, 0));
  _apActive = true;  // vor applyTxPower(): Access-Point sendet mit 8,5 dBm
  applyTxPower();
  if (!ok) Log::add("Access-Point konnte nicht gestartet werden");
  _dns.setErrorReplyCode(DNSReplyCode::NoError);
  _dns.start(53, "*", kApIp);
  // Automatisches Wiederverbinden wechselt staendig den Kanal und wuerde
  // Geraete am Access-Point trennen - solange er laeuft, nur gezielt in loop().
  WiFi.setAutoReconnect(false);
  _apActive = true;
  Log::add("Access-Point \"%s\" aktiv - http://%s", _apSsid.c_str(), kApIp.toString().c_str());
}

void NetworkManager::stopAp() {
  if (!_apActive) return;
  _dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  _apActive = false;
  applyTxPower();
  WiFi.setAutoReconnect(true);
  Log::add("Access-Point aus (WLAN steht)");
}

void NetworkManager::requestConnect(const String& ssid, const String& psk) {
  _newSsid = ssid;
  _newPsk = psk;
  _connectRequested = true;
}

void NetworkManager::loop() {
  if (_apActive) _dns.processNextRequest();

  if (_connectRequested) {
    _connectRequested = false;
    DeviceConfig c = _config.getConfig();
    c.wlanSsid = _newSsid;
    c.wlanPsk = _newPsk;
    _config.setConfig(c);
    WiFi.disconnect();
    startStation();
  }

  bool connected = isConnected();
  unsigned long now = millis();

  if (connected && !_wasConnected) {
    _connectedSinceMs = now;
    if (_everConnected) _reconnects++;
    _everConnected = true;
    Log::add("WLAN verbunden: %s, IP %s, Signal %d dBm, AP %s Kanal %d", WiFi.SSID().c_str(),
             WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.BSSIDstr().c_str(), (int)WiFi.channel());
    if (_reconnects) Log::save("WLAN wieder verbunden");
    if (g_pingState != PING_RUNNING) g_pingState = PING_IDLE;  // Ergebnis aus der Trennung verwerfen
    if (!_mdnsStarted && MDNS.begin(_hostname.c_str())) {
      MDNS.addService("http", "tcp", 80);
      _mdnsStarted = true;
      Log::add("mDNS: http://%s.local", _hostname.c_str());
    }
  } else if (!connected && _wasConnected) {
    _connectStartMs = _lastRetryMs = now;
    Log::add("WLAN-Verbindung verloren (Grund %d)", (int)_lastDiscReason);
  }
  _wasConnected = connected;

  // Router 15 min ohne Durchgang (auch nach Neuverbinden) -> Neustart
  if (_gwBadSinceMs && now - _gwBadSinceMs > kGwRestartAfterMs && !_hold && !_restartWhy) {
    _restartWhy = "Router 15 min nicht erreichbar";
  }

  if (connected) {
    ipCheckLoop(now);
    if (_apActive && now - _connectedSinceMs > kApOffAfterMs) stopAp();
    if (!_hold && !_apActive && _ipPhase == IpPhase::NONE) {
      gwLoop(now);
      roamLoop(now);
    }
    return;
  }
  if (!_config.getConfig().wlanSsid.length()) return;  // nur Access-Point, nichts zu verbinden

  // Gezielt angesteuerter Access-Point antwortet nicht -> wieder den staerksten nehmen
  if (_bssidPinned && now - _connectStartMs > kUnpinAfterMs) {
    _bssidPinned = false;
    Log::add("WLAN: gewaehlter Access-Point nicht erreichbar - verbinde mit dem staerksten");
    WiFi.begin(_config.getConfig().wlanSsid.c_str(), _config.getConfig().wlanPsk.c_str());
  }

  if (!_apActive && now - _connectStartMs > kApAfterMs) {
    Log::add("WLAN seit %lu s nicht erreichbar (Grund %d) - Access-Point dazu", kApAfterMs / 1000,
             (int)_lastDiscReason);
    Log::save("WLAN 5 min weg");
    startAp();
  }
  if (now - _connectStartMs > kNoWlanRestartMs && !_hold && !_restartWhy &&
      (!_apActive || WiFi.softAPgetStationNum() == 0)) {
    _restartWhy = "60 min ohne WLAN";
  }
  if (_apActive && now - _lastRetryMs > kRetryEveryMs && WiFi.softAPgetStationNum() == 0) {
    _lastRetryMs = now;
    WiFi.begin(_config.getConfig().wlanSsid.c_str(), _config.getConfig().wlanPsk.c_str());
  }
}

void NetworkManager::reconnectNow(const char* why) {
  Log::add("WLAN: %s - verbinde neu", why);
  Log::save(why);
  WiFi.disconnect();
  WiFi.begin(_config.getConfig().wlanSsid.c_str(), _config.getConfig().wlanPsk.c_str());
  _bssidPinned = false;
}

// Durchgang: Ping zum Router alle 2 min. Erst wenn er in diesem Lauf einmal
// geantwortet hat, zaehlen Fehlschlaege (ein Router, der Ping verwirft, soll
// keine Neuverbindungen ausloesen).
void NetworkManager::gwLoop(unsigned long now) {
  int st = g_pingState;
  if (st == PING_OK || st == PING_FAIL) {
    g_pingState = PING_IDLE;
    if (st == PING_OK) {
      if (_gwFails >= kGwFailsReconnect) Log::add("Router antwortet wieder");
      _gwPingWorks = true;
      _gwFails = 0;
      _gwBadSinceMs = 0;
    } else if (_gwPingWorks) {
      _gwFails++;
      if (!_gwBadSinceMs) _gwBadSinceMs = now ? now : 1;
      Log::add("Router %s antwortet nicht auf Ping (%u. Mal)", g_pingHost, (unsigned)_gwFails);
      if (_gwFails % kGwFailsReconnect == 0) {
        _gwResets++;
        reconnectNow("Router 3x ohne Antwort");
      }
    }
    return;
  }
  if (st == PING_RUNNING) return;
  // nach einem Fehlschlag schneller nachpruefen (30 s statt 2 min)
  unsigned long every = _gwFails ? 30000UL : kGwEveryMs;
  if (_lastGwCheckMs && now - _lastGwCheckMs < every) return;
  if (startPing(WiFi.gatewayIP())) _lastGwCheckMs = now;
}

// Roaming: bei schwachem Signal alle 15 min nach einem deutlich besseren Access-
// Point desselben WLANs suchen und ihn gezielt ansteuern.
void NetworkManager::roamLoop(unsigned long now) {
  if (_roamScan) {
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
      if (now - _roamScanStartMs > kRoamScanTimeoutMs) {
        _roamScan = false;
        WiFi.scanDelete();
      }
      return;
    }
    _roamScan = false;
    if (n < 0) return;  // Ergebnis schon von der Weboberflaeche abgeholt o. Fehler
    const String& ssid = _config.getConfig().wlanSsid;
    int cur = WiFi.RSSI();
    String curBssid = WiFi.BSSIDstr();
    int best = -1;
    for (int i = 0; i < n; i++) {
      if (WiFi.SSID(i) != ssid || WiFi.BSSIDstr(i) == curBssid) continue;
      if (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best)) best = i;
    }
    if (best >= 0 && WiFi.RSSI(best) >= cur + kRoamBetterDb) {
      uint8_t bssid[6];
      memcpy(bssid, WiFi.BSSID(best), 6);
      int ch = WiFi.channel(best);
      int rssi = WiFi.RSSI(best);
      String to = WiFi.BSSIDstr(best);
      WiFi.scanDelete();
      _roams++;
      Log::add("WLAN-Wechsel: %s (%d dBm) -> %s (%d dBm, Kanal %d)", curBssid.c_str(), cur, to.c_str(), rssi, ch);
      Log::save("WLAN-Wechsel");
      WiFi.begin(ssid.c_str(), _config.getConfig().wlanPsk.c_str(), ch, bssid);
      _bssidPinned = true;
      _connectStartMs = now;
      return;
    }
    WiFi.scanDelete();
    return;
  }
  if (_lastRoamCheckMs && now - _lastRoamCheckMs < kRoamEveryMs) return;
  if (now - _connectedSinceMs < 60000) return;  // erst nach einer Minute stabiler Verbindung
  _lastRoamCheckMs = now;
  if (WiFi.RSSI() >= kRoamBelowDbm) return;
  if (WiFi.scanComplete() != WIFI_SCAN_FAILED) return;  // andere Suche laeuft/Ergebnis liegt an
  if (WiFi.scanNetworks(true, false, false, 300) == WIFI_SCAN_FAILED) return;
  _roamScan = true;
  _roamScanStartMs = now;
}
