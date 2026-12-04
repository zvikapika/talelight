#pragma once

// Serial debug console for SD/catalog inspection and repair. Entirely gated by
// LOG_ENABLED (constants.h) -- in a production build these compile to no-ops
// and the port stays silent. Type "help" over serial for the command list.
void sdConsoleInit();
bool sdConsolePoll();   // call each loop; true if a command was handled
