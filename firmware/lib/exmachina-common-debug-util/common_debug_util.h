#pragma once

// debug_util — project-agnostic serial command console.
//
// The library owns only the mechanism: reading lines off Serial, matching them
// against a command table, and three built-in commands (help, heap, restart).
// Every project-specific command is supplied by the caller as a DebugCommand
// table, so nothing app-shaped lives in here.
//
// The library is NOT compile-gated itself. Each project keeps its own gate
// (StoryBox: DEBUG_CONSOLE_ENABLED, TaleLight: LOG_ENABLED) around its command
// table and its setup/poll calls; when the console is off nothing references
// this library and -gc-sections drops it entirely.
//
// Console output goes to Serial directly, never through the DBG* macros: an
// interactive console whose replies vanish under -DDEBUG_ENABLED=0 is useless.
//
// Typical use:
//
//   static char _lineBuf[DEBUG_CMD_BUF_LEN];
//   static const DebugCommand _cmds[] = {
//     { "wifi clear", _cmdWifiClear, "erase all WiFi credentials" },
//     { "vol",        _cmdVol,       "show or set playback volume (0-100)" },
//   };
//   DebugConsoleConfig cfg;
//   cfg.commands     = _cmds;
//   cfg.commandCount = sizeof(_cmds) / sizeof(_cmds[0]);
//   cfg.lineBuf      = _lineBuf;
//   cfg.lineBufLen   = sizeof(_lineBuf);
//   cfg.title        = "StoryBox";
//   debugConsoleSetup(cfg);

#include <Arduino.h>

// One console command. `name` may contain spaces ("del story", "wifi clear") —
// matching is longest-prefix, so multi-word commands and a bare command that
// takes an argument can coexist. `arg` is whatever follows the matched name
// with leading spaces trimmed, "" when there is nothing.
struct DebugCommand {
  const char *name;
  void      (*handler)(const char *arg);
  const char *help;   // one line shown by `help`; nullptr hides the command
};

struct DebugConsoleConfig {
  const DebugCommand *commands     = nullptr;
  int                 commandCount = 0;

  // Caller-owned line buffer, so its size lives in the project's constants.h.
  char               *lineBuf      = nullptr;
  size_t              lineBufLen   = 0;

  const char         *title        = nullptr;  // banner shown by `help`
  bool                echo         = false;    // print "> cmd" before dispatching
};

void debugConsoleSetup(const DebugConsoleConfig &cfg);

// Call once per main loop iteration. Returns true if a command was handled,
// which callers can use to defer an idle sleep.
bool debugConsolePoll();

// Print the command list (title, built-ins, then the registered table). Exposed
// so a project can show it at boot as well as from the `help` command.
void debugConsolePrintHelp();
