"""
Decision logic of firmware/publish_hook.py (the PlatformIO post-build hook),
kept free of SCons and network so scripts/test_fw_publish_policy.py can test it
with plain python3:   python3 firmware/scripts/test_fw_publish_policy.py

Publishing is OPT-IN, there is no prompt:
  pio run -e esp32dev / -t upload        -> nothing published, one line:
      Not published (set TL_PUBLISH=1 to upload, TL_ACTIVATE=1 to also activate)
  TL_PUBLISH=1                           -> upload to your firmware store only
  TL_ACTIVATE=1 (with or without TL_PUBLISH=1)
                                         -> upload (if the store does not hold
                                            this build yet), then activate it
  TL_ALLOW_ROLLBACK=1                    -> activation may go to an OLDER version
  TL_PUBLISH_DRYRUN=1                    -> print the planned commands, run nothing
  TL_PROJECT=<id>                        -> the Firebase project; else derived
                                            from TL_SITE_HOST in include/user_config.h
The safety checks themselves (same version with a different binary, version
not in the store, public object != store, rollback) live in
tools/publish_firmware.js, which this hook runs.
"""
import re

TRUE = {"1", "true", "yes", "y", "on"}

NONE = "none"                        # print the one line, do nothing
SKIP_DIAG = "skip-diagnostic"        # diagnostic touch firmware: never published
PUBLISH = "publish"                  # upload only
PUBLISH_ACTIVATE = "publish+activate"

NOT_PUBLISHED_LINE = "Not published (set TL_PUBLISH=1 to upload, TL_ACTIVATE=1 to also activate)"


def flag(env, name):
    """True only for a clear yes (1/true/yes/y/on); anything else is False (fail closed)."""
    return (env.get(name) or "").strip().lower() in TRUE


def diagnostic_reason(env):
    """TOUCH_COLLECT_MODE / TOUCH_LIVE_MODE builds (select_touch_collect_mode.py)
    are one-unit bench firmware: never published."""
    for mode in ("TOUCH_COLLECT_MODE", "TOUCH_LIVE_MODE"):
        v = (env.get(mode) or "").strip()
        if v and v != "0":
            return mode
    return None


def decide(env):
    if not (flag(env, "TL_PUBLISH") or flag(env, "TL_ACTIVATE")):
        return NONE
    if diagnostic_reason(env):
        return SKIP_DIAG
    return PUBLISH_ACTIVATE if flag(env, "TL_ACTIVATE") else PUBLISH


_HOST_RE = re.compile(r'^\s*#\s*define\s+TL_SITE_HOST\s+"([^"]*)"', re.M)
_PROJECT_RE = re.compile(r"^[a-z][a-z0-9-]{4,28}[a-z0-9]$")   # Google Cloud project id rules
PLACEHOLDER_PROJECT = "your-project-id"


def site_host(user_config_text):
    m = _HOST_RE.search(user_config_text or "")
    return m.group(1).strip() if m else None


def project_from_host(host):
    """<id>.web.app / <id>.firebaseapp.com -> <id>; anything else (a custom
    domain, a second Hosting site name we cannot map) -> None."""
    m = re.match(r"^([a-z0-9-]+)\.(web\.app|firebaseapp\.com)$", (host or "").strip().lower())
    return m.group(1) if m else None


def resolve_project(env, user_config_text):
    """(project_id, None) or (None, error message)."""
    p = (env.get("TL_PROJECT") or "").strip()
    src = "TL_PROJECT"
    if not p:
        host = site_host(user_config_text)
        if user_config_text is None:
            return None, "include/user_config.h not found and TL_PROJECT not set"
        p = project_from_host(host) or ""
        src = f'TL_SITE_HOST "{host}"'
        if not p:
            return None, (f'cannot derive the Firebase project from TL_SITE_HOST "{host}" '
                          "(only <id>.web.app / <id>.firebaseapp.com): set TL_PROJECT=<project-id>")
    if p == PLACEHOLDER_PROJECT:
        return None, f"{src} is still the placeholder {PLACEHOLDER_PROJECT}: set your project id"
    if not _PROJECT_RE.match(p):
        return None, f'"{p}" (from {src}) is not a valid Google Cloud project id: set TL_PROJECT=<project-id>'
    return p, None


def commands(mode, project, bin_path, version, allow_rollback=False):
    """The tools/publish_firmware.js argument lists to run, in order. For
    PUBLISH_ACTIVATE the second step is guarded by the first one's success and
    activates THIS build only (--expect-sha256 is added by the hook)."""
    common = ["--project", project, "--version", version]
    up = ["upload"] + common + ["--bin", bin_path]
    if mode == PUBLISH:
        return [up]
    if mode == PUBLISH_ACTIVATE:
        act = ["activate"] + common
        if allow_rollback:
            act.append("--allow-rollback")
        return [up, act]
    return []
