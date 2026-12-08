"""
Tests for fw_publish_policy.py (the decision logic of firmware/publish_hook.py).
No network, no PlatformIO:   python3 firmware/scripts/test_fw_publish_policy.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fw_publish_policy as P  # noqa: E402

CFG = '#pragma once\n#define TL_SITE_HOST   "%s"\n#define TL_TZ_INFO "UTC0"\n'


class Decide(unittest.TestCase):
    def test_default_never_publishes(self):
        self.assertEqual(P.decide({}), P.NONE)
        for v in ("", "0", "false", "no", "off", "maybe"):
            self.assertEqual(P.decide({"TL_PUBLISH": v, "TL_ACTIVATE": v}), P.NONE, v)

    def test_dryrun_or_rollback_alone_publish_nothing(self):
        self.assertEqual(P.decide({"TL_PUBLISH_DRYRUN": "1"}), P.NONE)
        self.assertEqual(P.decide({"TL_ALLOW_ROLLBACK": "1"}), P.NONE)

    def test_switches(self):
        self.assertEqual(P.decide({"TL_PUBLISH": "1"}), P.PUBLISH)
        self.assertEqual(P.decide({"TL_PUBLISH": "yes"}), P.PUBLISH)
        self.assertEqual(P.decide({"TL_ACTIVATE": "1"}), P.PUBLISH_ACTIVATE)
        self.assertEqual(P.decide({"TL_PUBLISH": "1", "TL_ACTIVATE": "1"}), P.PUBLISH_ACTIVATE)
        self.assertEqual(P.decide({"TL_PUBLISH": "0", "TL_ACTIVATE": "true"}), P.PUBLISH_ACTIVATE)

    def test_diagnostic_builds_never_publish(self):
        self.assertEqual(P.decide({"TL_PUBLISH": "1", "TOUCH_COLLECT_MODE": "1"}), P.SKIP_DIAG)
        self.assertEqual(P.decide({"TL_ACTIVATE": "1", "TOUCH_LIVE_MODE": "1"}), P.SKIP_DIAG)
        self.assertEqual(P.decide({"TL_PUBLISH": "1", "TOUCH_LIVE_MODE": "0"}), P.PUBLISH)

    def test_not_published_line(self):
        self.assertEqual(P.NOT_PUBLISHED_LINE,
                         "Not published (set TL_PUBLISH=1 to upload, TL_ACTIVATE=1 to also activate)")


class Project(unittest.TestCase):
    def test_from_host(self):
        self.assertEqual(P.project_from_host("my-project.web.app"), "my-project")
        self.assertEqual(P.project_from_host("my-project.firebaseapp.com"), "my-project")
        self.assertIsNone(P.project_from_host("lights.example.com"))
        self.assertIsNone(P.project_from_host(""))

    def test_resolve(self):
        self.assertEqual(P.resolve_project({}, CFG % "my-project.web.app"), ("my-project", None))
        self.assertEqual(P.resolve_project({"TL_PROJECT": "other-proj"}, CFG % "my-project.web.app"), ("other-proj", None))
        self.assertEqual(P.resolve_project({"TL_PROJECT": "other-proj"}, None), ("other-proj", None))
        for env, cfg in (({}, CFG % "lights.example.com"), ({}, None), ({}, "no host here"),
                         ({}, CFG % "your-project-id.web.app"), ({"TL_PROJECT": "Bad_Id"}, None),
                         ({"TL_PROJECT": "your-project-id"}, None)):
            p, err = P.resolve_project(env, cfg)
            self.assertIsNone(p, (env, cfg))
            self.assertTrue(err, (env, cfg))
        self.assertIn("TL_PROJECT", P.resolve_project({}, CFG % "lights.example.com")[1])

    def test_ignores_commented_host(self):
        cfg = '// #define TL_SITE_HOST "old-one.web.app"\n#define TL_SITE_HOST "new-one.web.app"\n'
        self.assertEqual(P.resolve_project({}, cfg), ("new-one", None))


class Commands(unittest.TestCase):
    def test_publish(self):
        self.assertEqual(P.commands(P.PUBLISH, "my-project", "/b/firmware.bin", "3.7.63"),
                         [["upload", "--project", "my-project", "--version", "3.7.63", "--bin", "/b/firmware.bin"]])

    def test_publish_activate(self):
        c = P.commands(P.PUBLISH_ACTIVATE, "my-project", "/b/firmware.bin", "3.7.63")
        self.assertEqual([s[0] for s in c], ["upload", "activate"])
        self.assertNotIn("--allow-rollback", c[1])
        c = P.commands(P.PUBLISH_ACTIVATE, "my-project", "/b/firmware.bin", "3.7.63", allow_rollback=True)
        self.assertIn("--allow-rollback", c[1])

    def test_nothing(self):
        self.assertEqual(P.commands(P.NONE, "p", "b", "1.2.3"), [])
        self.assertEqual(P.commands(P.SKIP_DIAG, "p", "b", "1.2.3"), [])


if __name__ == "__main__":
    unittest.main(verbosity=1)
