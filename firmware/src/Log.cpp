#include "Log.h"

#include <LittleFS.h>
#include <stdarg.h>
#include <time.h>

namespace {
constexpr int kLines = 60;
constexpr int kLineLen = 120;
char g_buf[kLines][kLineLen];
int g_next = 0;
int g_count = 0;
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
}  // namespace

namespace Log {

static unsigned long g_bootMs = 0;

void markBoot() { g_bootMs = millis(); }
unsigned long uptimeMs() { return millis() - g_bootMs; }

void add(const char* fmt, ...) {
  char msg[kLineLen - 16];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);

  unsigned long s = uptimeMs() / 1000;
  char line[kLineLen];
  snprintf(line, sizeof(line), "[%3lu:%02lu:%02lu] %s", s / 3600, (s / 60) % 60, s % 60, msg);
  Serial.println(line);

  portENTER_CRITICAL(&g_mux);
  strlcpy(g_buf[g_next], line, kLineLen);
  g_next = (g_next + 1) % kLines;
  if (g_count < kLines) g_count++;
  portEXIT_CRITICAL(&g_mux);
}

String text() {
  String out;
  out.reserve(g_count * 60);
  portENTER_CRITICAL(&g_mux);
  int start = (g_next - g_count + kLines) % kLines;
  int n = g_count;
  portEXIT_CRITICAL(&g_mux);
  for (int i = 0; i < n; i++) {
    out += g_buf[(start + i) % kLines];
    out += '\n';
  }
  return out;
}

namespace {
constexpr const char* kSaveFile = "/log-save.txt";
constexpr const char* kPrevFile = "/log-prev.txt";
unsigned long g_lastSaveMs = 0;
}  // namespace

void save(const char* why, bool force) {
  unsigned long now = millis();
  if (!force && g_lastSaveMs && now - g_lastSaveMs < 10UL * 60UL * 1000UL) return;
  g_lastSaveMs = now ? now : 1;
  fs::File f = LittleFS.open(kSaveFile, "w");
  if (!f) return;
  char head[120];
  unsigned long s = uptimeMs() / 1000;
  time_t t = time(nullptr);
  char when[24] = "Uhrzeit unbekannt";
  if (t > 1700000000) {
    struct tm lt;
    localtime_r(&t, &lt);
    strftime(when, sizeof(when), "%d.%m.%Y %H:%M:%S", &lt);
  }
  snprintf(head, sizeof(head), "--- gesichert %s nach %lu:%02lu:%02lu Laufzeit: %s ---\n", when, s / 3600,
           (s / 60) % 60, s % 60, why);
  f.print(head);
  f.print(text());
  f.close();
}

void rotateSaved() {
  if (!LittleFS.exists(kSaveFile)) return;
  LittleFS.remove(kPrevFile);
  LittleFS.rename(kSaveFile, kPrevFile);
}

String previousText() {
  fs::File f = LittleFS.open(kPrevFile, "r");
  if (!f) return String("(keine Sicherung aus einem frueheren Lauf)\n");
  String out = f.readString();
  f.close();
  return out;
}

}  // namespace Log
