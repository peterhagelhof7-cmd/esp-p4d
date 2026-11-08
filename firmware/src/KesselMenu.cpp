// ***************************************************************************
// ESP-P4d - Kesselmenue einlesen (NUR LESEN): Menuebaum 0x37/0x38, danach je
// Eintrag die Einstellung (0x55) bzw. den Ein-/Ausgang (0x44-0x46). Ablauf und
// Auswahl der Typen wie linux-p4d specific.c initMenu()/updateParameter().
// Es gibt hier keinen Weg, etwas in den Kessel zu schreiben.
// ***************************************************************************
#include <algorithm>

#include "KesselManager.h"
#include "Log.h"

namespace {
constexpr size_t kMaxMenu = 4000;          // Schutz gegen endlose Listen
constexpr uint8_t kMaxMenuRestarts = 10;   // seltener COM1-Fehler im Baum -> von vorn
constexpr size_t kMaxFind = 150;
constexpr size_t kMaxLevel = 400;          // Eintraege je Ebene in einer Antwort
}  // namespace

bool KesselManager::requestMenuScan(String& reason, uint16_t gapMs, uint8_t spacer) {
  _menuGapMs = gapMs > 500 ? 500 : gapMs;
  _menuSpacer = spacer > 2 ? 0 : spacer;
  if (_menuPhase != menuIdle || _menuRequested) {
    reason = "Das Kesselmenü wird gerade schon gelesen.";
    return false;
  }
  if (!_connected) {
    reason = "Die Heizung antwortet gerade nicht auf COM1.";
    return false;
  }
  _menuRequested = true;
  reason = "Kesselmenü wird gelesen (Menübaum etwa 40 s am Stück, danach die Einstellungen).";
  return true;
}

void KesselManager::startMenuScan() {
  _menuRequested = false;
  size_t need = kMaxMenu * sizeof(MenuEntry);
  size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (largest < need + 32768) {
    _menuNote = "zu wenig freier Speicher";
    Log::add("Kesselmenü nicht gelesen: zu wenig Speicher (%u KB frei am Stück)", (unsigned)(largest / 1024));
    return;
  }
  MenuList().swap(_menuNew);
  _menuNew.reserve(kMaxMenu);
  _menuPhase = menuItems;
  _menuReads = 0;
  _menuNext = 0;
  _menuFailures = 0;
  _menuStartMs = millis();
  _menuNote = "";
  _menuSame = 0;
  Log::add("Lese Kesselmenü (Pause %u ms, Zwischenabfrage %u) ...", (unsigned)_menuGapMs, (unsigned)_menuSpacer);
}

void KesselManager::finishMenu(bool ok, const char* noteIn) {
  String noteCopy = noteIn ? noteIn : "";  // noteIn kann auf _menuNote zeigen
  const char* note = noteCopy.c_str();
  {
    std::lock_guard<std::mutex> lock(_mu);
    if (ok) {
      _menu.swap(_menuNew);
      _menuDoneMs = millis();
      _menuTookMs = _menuDoneMs - _menuStartMs;
    }
    MenuList().swap(_menuNew);
    _menuPhase = menuIdle;
    _menuNote = note ? note : "";
  }
  if (ok) {
    Log::add("Kesselmenü: %u Einträge in %lu s%s%s", (unsigned)_menu.size(), _menuTookMs / 1000,
             note && *note ? ", " : "", note ? note : "");
  } else {
    Log::add("Kesselmenü abgebrochen: %s", note ? note : "");
  }
}

bool KesselManager::menuNeedsParameter(uint8_t type) {
  switch (type) {
    case P4Com::mstPar: case P4Com::mstParDig: case P4Com::mstParZeit: case P4Com::mstParWeekday:
    case P4Com::mstParSet: case P4Com::mstParSet1: case P4Com::mstParSet2: case P4Com::mstWorkMode:
      return true;
    default:
      return false;
  }
}

uint8_t KesselManager::menuIoCommand(uint8_t type) {
  switch (type) {
    case P4Com::mstDigOut: return P4Com::cmdGetDigOut;
    case P4Com::mstAnlOut: return P4Com::cmdGetAnlOut;
    case P4Com::mstDigIn:  return P4Com::cmdGetDigIn;
    default:               return 0;
  }
}

const char* KesselManager::menuTypeName(uint8_t type) {
  switch (type) {
    case P4Com::mstMesswert: case P4Com::mstMesswert1: return "Messwert";
    case P4Com::mstPar:        return "Einstellung";
    case P4Com::mstParDig:     return "Ja/Nein";
    case P4Com::mstParZeit:    return "Uhrzeit";
    case P4Com::mstParWeekday: return "Wochentag";
    case P4Com::mstParSet: case P4Com::mstParSet1: case P4Com::mstParSet2: return "Auswahl";
    case P4Com::mstWorkMode:   return "Betriebsart";
    case P4Com::mstDigOut:     return "Ausgang digital";
    case P4Com::mstAnlOut:     return "Ausgang analog";
    case P4Com::mstDigIn:      return "Eingang digital";
    case P4Com::mstFirmware:   return "Software";
    default:                   return "";
  }
}

// Ein Schritt = hoechstens eine COM1-Transaktion.
void KesselManager::stepMenu() {
  if (_menuPhase == menuItems) {
    // Optionale Ruhepause (Versuchsoption ?gap=; 20-300 ms halfen NICHT).
    if (_menuGapMs) delay(_menuGapMs);
    // Am S3200 (Software 50.04.05.07) gesehen: zwei Menue-Anfragen direkt
    // hintereinander beantwortet der Kessel immer mit dem ersten Eintrag
    // (Antwort-Befehl 0x37). Mit einer anderen lesenden Abfrage dazwischen
    // laeuft der Baum sauber durch (1327 Eintraege): 1 = Check (Standard),
    // 2 = erster Wert aus dem Katalog, 0 = aus (wie linux-p4d).
    if (_menuReads > 0 && _menuSpacer) {
      bool ok;
      if (_menuSpacer == 2 && !_values.empty()) {
        int16_t raw;
        ok = _p4.getValue(_values[0].spec.address, raw);
      } else {
        ok = _p4.check();
      }
      result(ok);
    }
    P4Com::MenuItem m;
    P4Com::ListResult r = _p4.getMenuItem(_menuReads == 0, m);
    result(r != P4Com::listFail);
    if (r == P4Com::listFail) {
      // mitten im Baum abgebrochen: wie beim Werte-Katalog von vorn
      if (++_menuFailures > kMaxMenuRestarts) {
        finishMenu(false, "COM1-Fehler beim Lesen des Menübaums");
        return;
      }
      _menuNew.clear();
      _menuReads = 0;
      return;
    }
    if (r == P4Com::listEnd) {
      _menuPhase = menuParams;
      _menuNext = 0;
      Log::add("Kesselmenü: %u Einträge, lese Einstellungen ...", (unsigned)_menuNew.size());
      return;
    }
    _menuReads++;
    if (r == P4Com::listOk && !_menuNew.empty()) {
      // Kessel bleibt haengen (liefert immer denselben Eintrag): abbrechen statt 4000x Muell
      const MenuEntry& l = _menuNew.back();
      bool same = l.type == m.type && l.parent == m.parent && l.child == m.child && l.address == m.address &&
                  strncmp(l.title, m.description, sizeof(l.title) - 1) == 0;
      _menuSame = same ? _menuSame + 1 : 0;
      if (_menuSame >= 20) {
        _menuNew.clear();
        finishMenu(false, "Kessel liefert immer denselben Menüeintrag (ohne Zwischenabfrage?)");
        return;
      }
    }
    if (r == P4Com::listOk) {
      MenuEntry e;
      e.type = m.type;
      e.parent = m.parent;
      e.child = m.child;
      e.address = m.address;
      strlcpy(e.title, m.description, sizeof(e.title));
      _menuNew.push_back(e);
      if (_menuNew.size() >= kMaxMenu) {
        _menuPhase = menuParams;
        _menuNext = 0;
        _menuNote = "Menü nach 4000 Einträgen abgeschnitten";
      }
    }
    return;
  }

  // menuParams: bis zum naechsten Eintrag springen, der etwas zu lesen hat
  while (_menuNext < _menuNew.size()) {
    MenuEntry& e = _menuNew[_menuNext++];
    if (e.child) continue;  // Untermenue: kein eigener Wert
    uint8_t io = menuIoCommand(e.type);
    if (io) {
      uint8_t mode, state;
      bool ok = _p4.getIo(io, e.address, mode, state);
      result(ok);
      if (ok) {
        e.got = 2;
        e.ioMode = mode;
        e.ioState = state;
        if (e.type == P4Com::mstAnlOut) strlcpy(e.unit, "%", sizeof(e.unit));
      } else {
        _menuFailures++;
      }
      return;
    }
    if (!menuNeedsParameter(e.type)) continue;
    // wie linux-p4d: Adresse 0 nur bei Zahl-Parametern, 9997-9999 dauern lange und liefern nichts
    if ((e.address == 0 && e.type != P4Com::mstPar) || (e.address >= 9997 && e.address <= 9999)) continue;
    P4Com::Parameter p;
    P4Com::ParResult r = _p4.getParameter(e.address, p);
    result(r != P4Com::parFail);
    if (r == P4Com::parOk) {
      e.got = 1;
      e.value = p.value;
      e.min = p.min;
      e.max = p.max;
      e.def = p.def;
      e.digits = p.digits;
      e.factor = p.factor ? p.factor : 1;
      strlcpy(e.unit, p.unit, sizeof(e.unit));
    } else if (r == P4Com::parNone) {
      e.got = 3;
    } else {
      _menuFailures++;
    }
    return;
  }
  finishMenu(true, _menuNote.c_str());
}

int KesselManager::findGroup(uint16_t child) const {
  if (!child) return -1;
  for (size_t i = 0; i < _menu.size(); i++)
    if (_menu[i].child == child) return (int)i;
  return -1;
}

void KesselManager::menuValueText(const MenuEntry& e, char* buf, size_t size, const char*& unit) {
  buf[0] = 0;
  unit = e.unit;
  if (e.type == P4Com::mstMesswert || e.type == P4Com::mstMesswert1) {
    unit = "";
    for (const Value& v : _values) {
      if (v.spec.address != e.address) continue;
      if (v.valid && !sensorMissing(v)) {
        String n;
        appendNumber(n, v);
        strlcpy(buf, n.c_str(), size);
        unit = v.spec.unit;
      } else if (sensorMissing(v)) {
        strlcpy(buf, "Fühler fehlt", size);
      }
      break;
    }
  } else if (e.type == P4Com::mstFirmware) {
    strlcpy(buf, _version, size);
  } else if (e.got == 1) {
    if (e.type == P4Com::mstParDig) {
      strlcpy(buf, e.value ? "ja" : "nein", size);
    } else if (e.type == P4Com::mstParZeit) {
      snprintf(buf, size, "%02d:%02d", e.value / 60, e.value % 60);
      unit = "Uhr";
    } else {
      snprintf(buf, size, "%.*f", e.digits, (double)e.value / (e.factor ? e.factor : 1));
    }
  } else if (e.got == 2) {
    if (e.type == P4Com::mstAnlOut) {
      if (e.ioMode == 0xFF) snprintf(buf, size, "%u (auto)", e.ioState);
      else snprintf(buf, size, "%u (Modus %u)", e.ioState, e.ioMode);
    } else {
      char m = (char)e.ioMode;
      if (m >= 0x20 && m < 0x7F) snprintf(buf, size, "%s (%c)", e.ioState ? "an" : "aus", m);
      else snprintf(buf, size, "%s", e.ioState ? "an" : "aus");
    }
  }
}

void KesselManager::appendMenuValue(String& out, const MenuEntry& e) {
  char buf[40];
  const char* unit;
  menuValueText(e, buf, sizeof(buf), unit);
  out += ",\"v\":";
  appendEscaped(out, buf);
  out += ",\"u\":";
  appendEscaped(out, unit);
  if (e.got == 1 && e.type != P4Com::mstParDig && e.type != P4Com::mstParZeit) {
    out += ",\"min\":";
    out += e.min;
    out += ",\"max\":";
    out += e.max;
    out += ",\"def\":";
    out += e.def;
  }
  if (e.got == 3) out += ",\"na\":true";
}

void KesselManager::appendMenuEntry(String& out, size_t i) {
  const MenuEntry& e = _menu[i];
  char a[8];
  snprintf(a, sizeof(a), "0x%04X", e.address);
  out += "{\"i\":";
  out += (unsigned)i;
  out += ",\"t\":";
  out += e.type;
  out += ",\"tn\":";
  appendEscaped(out, e.child ? "Menü" : menuTypeName(e.type));
  out += ",\"a\":\"";
  out += a;
  out += "\",\"p\":";
  out += e.parent;
  out += ",\"c\":";
  out += e.child;
  out += ",\"n\":";
  appendEscaped(out, e.title);
  appendMenuValue(out, e);
  out += "}";
}

// "Hauptmenü > Solar > Einstellungen" fuer einen Eintrag mit diesem parent
String KesselManager::menuPath(uint16_t parent) {
  String parts[12];
  int n = 0;
  int g = findGroup(parent);
  while (g >= 0 && n < 12) {
    parts[n++] = _menu[g].title;
    uint16_t up = _menu[g].parent;
    if (up == parent) break;  // Schleife im Baum
    parent = up;
    g = findGroup(parent);
  }
  String out;
  for (int k = n - 1; k >= 0; k--) {
    if (out.length()) out += " > ";
    out += parts[k];
  }
  return out;
}

String KesselManager::menuStatusJson() {
  String o = "{\"phase\":\"";
  o += _menuPhase == menuItems ? "items" : (_menuPhase == menuParams ? "params" : (_menuRequested ? "queued" : "idle"));
  o += "\",\"count\":";
  o += (unsigned)_menu.size();
  o += ",\"loading\":";
  o += (unsigned)(_menuPhase == menuIdle ? 0 : _menuNew.size());
  o += ",\"progress\":";
  o += (unsigned)(_menuPhase == menuParams ? _menuNext : 0);
  o += ",\"failures\":";
  o += _menuFailures;
  o += ",\"ago\":";
  o += _menuDoneMs ? String((millis() - _menuDoneMs) / 1000) : String("-1");
  o += ",\"took\":";
  o += _menuTookMs / 1000;
  o += ",\"connected\":";
  o += _connected ? "true" : "false";
  o += ",\"note\":";
  appendEscaped(o, _menuNote.c_str());
  o += "}";
  return o;
}

// parent 0 = Hauptmenue: die Ebene unter dem Wurzeleintrag (Typ 0x28, am S3200
// child 1: Anlage, Heizen, Wasser, Solar, Puffer, Kessel, Hand). Ohne Wurzel-
// eintrag alle Eintraege, deren parent kein Untermenue ist. Eintraege ohne
// Platz im Baum (z. B. Menues nicht vorhandener Folgekessel) findet die Suche.
String KesselManager::menuChildrenJson(uint16_t parent) {
  String st = menuStatusJson();
  std::lock_guard<std::mutex> lock(_mu);
  if (parent == 0) {
    for (const MenuEntry& e : _menu) {
      if (e.type == 0x28 && e.child) {  // mstMenuRoot
        parent = e.child;
        break;
      }
    }
  }
  String o;
  o.reserve(4096);
  o += "{\"status\":";
  o += st;
  o += ",\"parent\":";
  o += parent;
  o += ",\"path\":[";
  // Pfad bis zur Wurzel (fuer die Brotkruemel-Navigation)
  int chain[12], n = 0;
  uint16_t p = parent;
  int g = findGroup(p);
  while (g >= 0 && n < 12) {
    chain[n++] = g;
    if (_menu[g].parent == p) break;
    p = _menu[g].parent;
    g = findGroup(p);
  }
  for (int k = n - 1; k >= 0; k--) {
    o += k == n - 1 ? "{\"c\":" : ",{\"c\":";
    o += _menu[chain[k]].child;
    o += ",\"n\":";
    appendEscaped(o, _menu[chain[k]].title);
    o += "}";
  }
  o += "],\"items\":[";
  size_t hits = 0;
  bool more = false;
  for (size_t i = 0; i < _menu.size(); i++) {
    const MenuEntry& e = _menu[i];
    bool hit = parent ? e.parent == parent : findGroup(e.parent) < 0;
    if (!hit) continue;
    if (hits >= kMaxLevel) {  // Antwort klein halten (sonst reicht der Speicher nicht)
      more = true;
      break;
    }
    if (hits++) o += ",";
    appendMenuEntry(o, i);
  }
  o += "],\"more\":";
  o += more ? "true" : "false";
  o += "}";
  return o;
}

String KesselManager::menuFindJson(const String& query) {
  String q = query;
  q.trim();
  q.toLowerCase();
  std::lock_guard<std::mutex> lock(_mu);
  String o = "{\"items\":[";
  size_t hits = 0;
  if (q.length()) {
    char addr[8];
    for (size_t i = 0; i < _menu.size() && hits < kMaxFind; i++) {
      String t = _menu[i].title;
      t.toLowerCase();
      snprintf(addr, sizeof(addr), "0x%04x", _menu[i].address);
      if (t.indexOf(q) < 0 && q != addr) continue;
      if (hits++) o += ",";
      appendMenuEntry(o, i);
      o.remove(o.length() - 1);  // Pfad vor das schliessende } setzen
      o += ",\"path\":";
      appendEscaped(o, menuPath(_menu[i].parent).c_str());
      o += "}";
    }
  }
  o += "],\"more\":";
  o += hits >= kMaxFind ? "true" : "false";
  o += "}";
  return o;
}

String KesselManager::menuCsv() {
  std::lock_guard<std::mutex> lock(_mu);
  String o;
  o.reserve(_menu.size() * 110 + 128);
  o += "\xEF\xBB\xBFPfad;Titel;Adresse;Typ;Wert;Einheit;Min;Max;Standard\r\n";  // BOM fuer Excel
  auto csv = [&o](const String& s, char end = ';') {
    String t = s;
    t.replace(";", ",");  // Trennzeichen im Text unschaedlich machen
    o += t;
    o += end;
  };
  for (size_t i = 0; i < _menu.size(); i++) {
    const MenuEntry& e = _menu[i];
    char val[40], a[8];
    const char* unit;
    menuValueText(e, val, sizeof(val), unit);
    bool num = e.got == 1 && e.type != P4Com::mstParDig && e.type != P4Com::mstParZeit;
    String v = val;
    if (num) v.replace(".", ",");  // Dezimalkomma fuer Excel
    snprintf(a, sizeof(a), "0x%04X", e.address);
    csv(menuPath(e.parent));
    csv(e.title);
    csv(a);
    csv(e.child ? "Menü" : menuTypeName(e.type));
    csv(v);
    csv(unit);
    csv(num ? String(e.min) : String());
    csv(num ? String(e.max) : String());
    csv(num ? String(e.def) : String(), '\r');
    o += '\n';
  }
  return o;
}
