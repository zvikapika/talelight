"""
PlatformIO post-build hook (env:esp32dev only): OPT-IN firmware publishing.

A plain `pio run -e esp32dev` or `pio run -e esp32dev -t upload` (USB flashing)
publishes NOTHING and prints one line:
  Not published (set TL_PUBLISH=1 to upload, TL_ACTIVATE=1 to also activate)

  TL_PUBLISH=1 pio run -e esp32dev      upload this build to YOUR firmware store,
                                        not activated
  TL_ACTIVATE=1 pio run -e esp32dev     upload (if needed) + make it the active
                                        version for all your lights
  TL_ALLOW_ROLLBACK=1                   allow activating an OLDER version
  TL_PUBLISH_DRYRUN=1                   print what would run, run nothing
  TL_PROJECT=<project-id>               default: from TL_SITE_HOST in
                                        include/user_config.h (<id>.web.app or
                                        <id>.firebaseapp.com)

It runs `node ../tools/publish_firmware.js upload|activate ...` (your gcloud
login, see that script), which refuses a version already stored with another
binary, a version not in the store or whose public object does not match it,
and a rollback without --allow-rollback. No prompt. A publish problem never
fails the build. Decision logic: scripts/fw_publish_policy.py (tests:
python3 scripts/test_fw_publish_policy.py).
"""
import hashlib
import os
import shlex
import subprocess
import sys

from SCons.Script import AlwaysBuild, Default  # noqa: E402

Import("env")  # noqa: F821  (injected by PlatformIO/SCons)

PROJ = env.subst("$PROJECT_DIR")  # noqa: F821
sys.path.insert(0, os.path.join(PROJ, "scripts"))
import fw_publish_policy as P  # noqa: E402

TAG = "[publish]"
PUBLISHER = os.path.normpath(os.path.join(PROJ, "..", "tools", "publish_firmware.js"))


def _read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return None


def _fw_version():
    import re
    m = re.search(r'#define\s+FW_VERSION\s+"(\d+\.\d+\.\d+)"', _read(os.path.join(PROJ, "include", "constants.h")) or "")
    return m.group(1) if m else None


def _run(args):
    cmd = ["node", PUBLISHER] + args
    print(f"{TAG} $ {' '.join(shlex.quote(a) for a in cmd)}", flush=True)
    try:
        r = subprocess.run(cmd, cwd=os.path.dirname(PUBLISHER), timeout=300)
        return r.returncode
    except Exception as e:  # no node, timeout
        print(f"{TAG} could not run the publisher: {e}")
        return 1


def _publish_step():
    mode = P.decide(os.environ)
    if mode == P.NONE:
        print(P.NOT_PUBLISHED_LINE)
        return
    if mode == P.SKIP_DIAG:
        print(f"{TAG} {P.diagnostic_reason(os.environ)} build: diagnostic firmware is never published")
        return
    project, err = P.resolve_project(os.environ, _read(os.path.join(PROJ, "include", "user_config.h")))
    if err:
        print(f"{TAG} NOT published: {err}")
        return
    version = _fw_version()
    if not version:
        print(f"{TAG} NOT published: no FW_VERSION in include/constants.h")
        return
    binp = os.path.join(env.subst("$BUILD_DIR"), "firmware.bin")  # noqa: F821
    if not os.path.exists(binp):
        print(f"{TAG} NOT published: {binp} missing")
        return
    with open(binp, "rb") as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    steps = P.commands(mode, project, binp, version, P.flag(os.environ, "TL_ALLOW_ROLLBACK"))
    if len(steps) > 1:
        steps[1] += ["--expect-sha256", sha]   # activate THIS build, nothing else
    print(f"{TAG} {mode}: {version} (sha256 {sha}) -> project {project}")
    if P.flag(os.environ, "TL_PUBLISH_DRYRUN"):
        for s in steps:
            print(f"{TAG} DRY RUN, would run: node {shlex.quote(PUBLISHER)} {' '.join(shlex.quote(a) for a in s)}")
        print(f"{TAG} DRY RUN: nothing uploaded or activated")
        return
    for s in steps:
        code = _run(s)
        if code != 0:
            print(f"{TAG} {s[0]} stopped (exit {code}); build still OK")
            return


def publish_step(target, source, env):  # noqa: ARG001
    try:
        _publish_step()
    except Exception as e:  # never fail the build over publishing
        print(f"{TAG} publish step error (build still OK): {e}")
    return None


if env.subst("$PIOENV") == "esp32dev":  # noqa: F821  (never for env:native)
    _bin = "$BUILD_DIR/${PROGNAME}.bin"
    # Runs on every build (also when firmware.bin is up to date) and before a
    # USB upload; decides from the TL_* switches only.
    _step = env.Alias("tl_publish_step", _bin, env.Action(publish_step, cmdstr=None))  # noqa: F821  (no echo)
    AlwaysBuild(_step)
    Default(_step)
    env.Depends("upload", _step)  # noqa: F821
