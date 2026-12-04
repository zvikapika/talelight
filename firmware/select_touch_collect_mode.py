"""
PlatformIO pre-build hook: read the TOUCH_COLLECT_MODE and TOUCH_LIVE_MODE
environment variables and inject them as preprocessor defines (same
mechanism as exmachina-talkieclockie's select_touch_diag_mode.py uses for
TOUCH_DIAG_MODE/POST_TOUCH_DIAG_MODE).

  TOUCH_COLLECT_MODE=1 pio run -e esp32dev -t upload
  TOUCH_LIVE_MODE=1    pio run -e esp32dev -t upload

Only touches esp32dev (the only real hardware env this project has).

Not setting either env var at all leaves constants.h's own
`#ifndef ... #define ... 0` defaults in effect -- a normal build/upload
with no env var set is completely unaffected by this script existing.
"""
import os

Import("env")  # noqa: F821  (injected by PlatformIO/SCons)

TAG = "[touch_collect_mode]"

pioenv = env.subst("$PIOENV")  # noqa: F821
if pioenv == "esp32dev":
    collect_val = os.environ.get("TOUCH_COLLECT_MODE")
    if collect_val:
        print(f"{TAG} TOUCH_COLLECT_MODE={collect_val} from environment -- diagnostic build")
        env.Append(CPPDEFINES=[("TOUCH_COLLECT_MODE", collect_val)])  # noqa: F821

    live_val = os.environ.get("TOUCH_LIVE_MODE")
    if live_val:
        print(f"{TAG} TOUCH_LIVE_MODE={live_val} from environment -- diagnostic build")
        env.Append(CPPDEFINES=[("TOUCH_LIVE_MODE", live_val)])  # noqa: F821
