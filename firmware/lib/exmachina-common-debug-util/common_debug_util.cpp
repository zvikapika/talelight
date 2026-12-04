#include "common_debug_util.h"

// ── Internal module state ─────────────────────────────────────────────────────
static DebugConsoleConfig _cfg;
static size_t             _lineLen = 0;

// ── Built-in commands ─────────────────────────────────────────────────────────
// Kept to what is true on any ESP32 project. Anything that needs app state
// belongs in the caller's table.

static void _cmdHelp(const char *) {
  debugConsolePrintHelp();
}

static void _cmdHeap(const char *) {
  Serial.println(F("---------- Heap ----------"));
  Serial.printf("  Free:        %u B\n", (unsigned int)ESP.getFreeHeap());
  Serial.printf("  Min free:    %u B\n", (unsigned int)ESP.getMinFreeHeap());
  Serial.printf("  Max alloc:   %u B\n", (unsigned int)ESP.getMaxAllocHeap());
  Serial.printf("  PSRAM free:  %u B\n", (unsigned int)ESP.getFreePsram());
  Serial.println(F("--------------------------"));
}

static void _cmdRestart(const char *) {
  Serial.println(F("Restarting..."));
  delay(100);   // let the line flush before the reset
  ESP.restart();
}

static const DebugCommand _builtins[] = {
  { "help",    _cmdHelp,    "this list" },
  { "heap",    _cmdHeap,    "heap / PSRAM report" },
  { "restart", _cmdRestart, "reboot device" },
};
static const int _builtinCount = sizeof(_builtins) / sizeof(_builtins[0]);

// ── Matching ──────────────────────────────────────────────────────────────────

// True when `line` starts with `name` and the next character ends the command
// word — so "vol" matches "vol" and "vol 40", but never "volume".
static bool _matches(const char *line, const char *name, size_t nameLen) {
  if (strncmp(line, name, nameLen) != 0) return false;
  return line[nameLen] == '\0' || line[nameLen] == ' ';
}

// Longest-prefix search, so "del story" wins over a registered "del".
static const DebugCommand *_findLongest(const DebugCommand *table, int count,
                                        const char *line, size_t *matchLen) {
  const DebugCommand *best = nullptr;
  size_t              bestLen = 0;
  for (int i = 0; i < count; i++) {
    if (!table[i].name || !table[i].handler) continue;
    size_t n = strlen(table[i].name);
    if (n > bestLen && _matches(line, table[i].name, n)) {
      best    = &table[i];
      bestLen = n;
    }
  }
  *matchLen = bestLen;
  return best;
}

static void _dispatch(char *line) {
  // Trim trailing whitespace, then ignore blank lines.
  size_t len = strlen(line);
  while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) line[--len] = '\0';
  if (len == 0) return;

  if (_cfg.echo) Serial.printf("> %s\n", line);

  size_t              appLen = 0, biLen = 0;
  const DebugCommand *app    = _findLongest(_cfg.commands, _cfg.commandCount, line, &appLen);
  const DebugCommand *bi     = _findLongest(_builtins, _builtinCount, line, &biLen);

  // A project may override a built-in by registering the same name; on an equal
  // match length the caller's table wins.
  const DebugCommand *cmd    = (app && appLen >= biLen) ? app : bi;
  size_t              cmdLen = (app && appLen >= biLen) ? appLen : biLen;

  if (!cmd) {
    Serial.printf("Unknown command: '%s'  (try 'help')\n", line);
    return;
  }

  const char *arg = line + cmdLen;
  while (*arg == ' ') arg++;
  cmd->handler(arg);
}

// ── Public API ────────────────────────────────────────────────────────────────

void debugConsoleSetup(const DebugConsoleConfig &cfg) {
  _cfg     = cfg;
  _lineLen = 0;
}

void debugConsolePrintHelp() {
  if (_cfg.title) Serial.printf("---------- %s debug commands ----------\n", _cfg.title);
  else            Serial.println(F("---------- debug commands ----------"));

  for (int i = 0; i < _cfg.commandCount; i++) {
    const DebugCommand &c = _cfg.commands[i];
    if (c.name && c.help) Serial.printf("  %-18s %s\n", c.name, c.help);
  }
  for (int i = 0; i < _builtinCount; i++) {
    Serial.printf("  %-18s %s\n", _builtins[i].name, _builtins[i].help);
  }
  Serial.println(F("------------------------------------------"));
}

bool debugConsolePoll() {
  if (!_cfg.lineBuf || _cfg.lineBufLen == 0) return false;

  bool handled = false;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      // CR+LF arrives as a terminator followed by an empty line, which
      // _dispatch() ignores — so both line endings work unchanged.
      if (_lineLen > 0) {
        _cfg.lineBuf[_lineLen] = '\0';
        _dispatch(_cfg.lineBuf);
        _lineLen = 0;
        handled  = true;
      }
    } else if (_lineLen < _cfg.lineBufLen - 1) {
      _cfg.lineBuf[_lineLen++] = c;
    }
  }
  return handled;
}
