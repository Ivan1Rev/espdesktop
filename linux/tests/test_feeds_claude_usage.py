"""Claude usage: the status-line script saves only rate_limits; the feed turns the saved
file into a valid ``info.claude_usage``. No network, no Claude Code, no real home folder."""
from __future__ import annotations

import io
import json
import os
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds.claude_usage import ClaudeUsageFeed, build_usage, model_key_for  # noqa: E402
from espdesktop_companion.protocol import Protocol  # noqa: E402

SCRIPT = Path(__file__).resolve().parents[1] / "tools" / "claude_usage_statusline.py"
NOW = 1796207580

# What Claude Code passes a status line (documented shape), with private-looking details.
STATUS_INPUT = {
    "cwd": "/home/someone/secret-project",
    "session_id": "abc123",
    "transcript_path": "/home/someone/.claude/projects/x/abc123.jsonl",
    "model": {"id": "claude-opus-5-5", "display_name": "Opus"},
    "workspace": {"current_dir": "/home/someone/secret-project", "project_dir": "/home/someone/secret-project"},
    "cost": {"total_cost_usd": 1.23},
    "rate_limits": {
        "five_hour": {"used_percentage": 42.4, "resets_at": NOW + 8040},
        "seven_day": {"used_percentage": 67.6, "resets_at": NOW + 325620},
        "seven_day_fable": {"used_percentage": 81.0, "resets_at": NOW + 325620},
    },
}


def load_script():
    import importlib.util
    spec = importlib.util.spec_from_file_location("claude_usage_statusline", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class StatusLineScriptTests(unittest.TestCase):
    def setUp(self) -> None:
        self.folder = tempfile.TemporaryDirectory()
        self.cache = Path(self.folder.name) / "cache"

    def tearDown(self) -> None:
        self.folder.cleanup()

    def run_script(self, text: str) -> subprocess.CompletedProcess:
        environment = {"PATH": os.environ.get("PATH", ""), "XDG_CACHE_HOME": str(self.cache), "HOME": self.folder.name}
        return subprocess.run([sys.executable, "-I", str(SCRIPT)], input=text.encode("utf-8"),
                              capture_output=True, timeout=10, env=environment, check=False)

    def saved_file(self) -> Path:
        return self.cache / "espdesktop-companion" / "claude-usage.json"

    def test_saves_only_rate_limits_privately_and_prints_a_short_line(self) -> None:
        started = time.monotonic()
        result = self.run_script(json.dumps(STATUS_INPUT))
        self.assertLess(time.monotonic() - started, 5.0)  # interpreter start included; the work itself is tiny
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.decode("utf-8"), "5h 42% · week 68%\n")
        self.assertEqual(result.stderr, b"")
        path = self.saved_file()
        self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
        saved = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(sorted(saved), ["rate_limits", "version", "written_at"])
        self.assertEqual(saved["rate_limits"], STATUS_INPUT["rate_limits"])  # the complete object
        text = path.read_text(encoding="utf-8")
        for private in ("secret-project", "abc123", "someone", "cost"):
            self.assertNotIn(private, text)
        self.assertEqual(sorted(os.listdir(path.parent)), ["claude-usage.json"])  # no temporary file left

    def test_never_fails_on_bad_input(self) -> None:
        for text in ("", "not json", "[1,2]", '{"rate_limits": 5}', '{"rate_limits": {"five_hour": "x"}}',
                     "\udcff".encode("utf-8", "surrogatepass").decode("utf-8", "replace")):
            with self.subTest(text=text):
                result = self.run_script(text)
                self.assertEqual(result.returncode, 0)
                self.assertEqual(result.stderr, b"")

    def test_no_rate_limits_writes_nothing(self) -> None:
        data = dict(STATUS_INPUT)
        del data["rate_limits"]
        result = self.run_script(json.dumps(data))
        self.assertEqual((result.returncode, result.stdout), (0, b""))
        self.assertFalse(self.saved_file().exists())

    def test_an_unwritable_cache_still_prints_nothing_and_exits_0(self) -> None:
        self.cache.write_text("a file where the folder should be")
        result = self.run_script(json.dumps(STATUS_INPUT))
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stderr, b"")

    def test_unchanged_limits_are_not_written_again(self) -> None:
        module = load_script()
        path = str(self.cache / "usage.json")
        self.assertEqual(module.main(io.StringIO(json.dumps(STATUS_INPUT)), path, NOW), "5h 42% · week 68%")
        first = os.stat(path).st_mtime_ns
        saved = json.loads(Path(path).read_text())
        module.main(io.StringIO(json.dumps(STATUS_INPUT)), path, NOW + 60)
        self.assertEqual(json.loads(Path(path).read_text()), saved)  # written_at kept: the file was not touched
        self.assertEqual(os.stat(path).st_mtime_ns, first)

    def test_only_one_window(self) -> None:
        module = load_script()
        self.assertEqual(module.status_text({"seven_day": {"used_percentage": 3}}), "week 3%")
        self.assertEqual(module.status_text({}), "")


class BuildUsageTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def saved(self, **limits) -> dict:
        return {"version": 1, "written_at": NOW - 30, "rate_limits": limits or STATUS_INPUT["rate_limits"]}

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.claude_usage", {"generation": 1, **fields}))
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.claude_usage", fields), [])

    def test_all_three_bars(self) -> None:
        fields = build_usage(self.saved(), now=NOW, model_label="Fable", model_key="seven_day_fable",
                             fallback_updated=1)
        self.assert_valid(fields)
        self.assertEqual(fields, {
            "updated": NOW - 30,
            "sessionPercent": 42, "sessionResetsAt": NOW + 8040,
            "weekPercent": 68, "weekResetsAt": NOW + 325620,
            "modelWeekLabel": "Fable", "modelWeekPercent": 81, "modelWeekResetsAt": NOW + 325620,
        })

    def test_only_the_documented_windows(self) -> None:
        limits = dict(STATUS_INPUT["rate_limits"])
        del limits["seven_day_fable"]
        fields = build_usage(self.saved(**limits), now=NOW, model_label="Fable", model_key="seven_day_fable",
                             fallback_updated=1)
        self.assert_valid(fields)
        self.assertNotIn("modelWeekPercent", fields)
        self.assertNotIn("modelWeekLabel", fields)

    def test_a_window_that_has_reset_is_dropped(self) -> None:
        limits = {"five_hour": {"used_percentage": 99, "resets_at": NOW - 1},
                  "seven_day": {"used_percentage": 50, "resets_at": NOW + 10}}
        fields = build_usage(self.saved(**limits), now=NOW, model_label="Fable", model_key="seven_day_fable",
                             fallback_updated=1)
        self.assert_valid(fields)
        self.assertEqual(fields, {"updated": NOW - 30, "weekPercent": 50, "weekResetsAt": NOW + 10})

    def test_nothing_known(self) -> None:
        for saved in (None, [], {"written_at": "x"}, {"written_at": NOW, "rate_limits": "x"},
                      {"written_at": NOW - 9 * 86400, "rate_limits": STATUS_INPUT["rate_limits"]}):
            with self.subTest(saved=saved):
                fields = build_usage(saved, now=NOW, model_label="Fable", model_key="seven_day_fable",
                                     fallback_updated=NOW - 100)
                self.assert_valid(fields)
                self.assertEqual(set(fields) - {"updated"}, set())

    def test_odd_values(self) -> None:
        limits = {"five_hour": {"used_percentage": 140.2}, "seven_day": {"used_percentage": -3, "resets_at": "x"},
                  "seven_day_fable": {"used_percentage": True}}
        fields = build_usage(self.saved(**limits), now=NOW, model_label="Fable", model_key="seven_day_fable",
                             fallback_updated=1)
        self.assert_valid(fields)
        self.assertEqual(fields, {"updated": NOW - 30, "sessionPercent": 100, "weekPercent": 0})

    def test_model_key(self) -> None:
        self.assertEqual(model_key_for("Fable", ""), "seven_day_fable")
        self.assertEqual(model_key_for("Opus 5", None), "seven_day_opus_5")
        self.assertEqual(model_key_for("Fable", "seven_day_opus"), "seven_day_opus")
        self.assertEqual(model_key_for("Fable", "../etc"), "seven_day_fable")


class FeedTests(unittest.TestCase):
    def setUp(self) -> None:
        self.folder = tempfile.TemporaryDirectory()
        self.path = Path(self.folder.name) / "usage.json"
        self.logs: list[str] = []
        self.feed = ClaudeUsageFeed(logger=self.logs.append, wall=lambda: NOW)
        self.feed.configure({**ClaudeUsageFeed.DEFAULTS, "usage_file": str(self.path)})

    def tearDown(self) -> None:
        self.folder.cleanup()

    def write(self, limits: dict, written: int = NOW - 30) -> None:
        self.path.write_text(json.dumps({"version": 1, "written_at": written, "rate_limits": limits}))

    def test_missing_file_gives_a_stable_message_with_nothing_known(self) -> None:
        first = self.feed.collect()
        self.assertEqual(first, {"updated": NOW})
        self.assertEqual(self.feed.collect(), first)  # unchanged: the manager sends nothing new

    def test_follows_the_file(self) -> None:
        self.write({"five_hour": {"used_percentage": 10, "resets_at": NOW + 60}})
        self.assertEqual(self.feed.collect()["sessionPercent"], 10)
        self.write({"five_hour": {"used_percentage": 11, "resets_at": NOW + 60}, "seven_day": {"used_percentage": 5}})
        os.utime(self.path, ns=(time.time_ns(), time.time_ns() + 10**9))
        fields = self.feed.collect()
        self.assertEqual((fields["sessionPercent"], fields["weekPercent"]), (11, 5))

    def test_label_and_key_from_settings(self) -> None:
        self.write({"seven_day_opus": {"used_percentage": 30, "resets_at": NOW + 99}})
        self.feed.configure({**ClaudeUsageFeed.DEFAULTS, "usage_file": str(self.path), "model_label": "Opus"})
        fields = self.feed.collect()
        self.assertEqual((fields["modelWeekLabel"], fields["modelWeekPercent"]), ("Opus", 30))
        self.assertEqual(self.logs, ["Info feed claude_usage: the Opus bar comes from rate_limits.seven_day_opus"])

    def test_broken_file(self) -> None:
        self.path.write_text("{not json")
        self.assertEqual(self.feed.collect(), {"updated": NOW})
        self.assertEqual(self.feed.collect(), {"updated": NOW})
        self.assertEqual(len(self.logs), 1)
        self.assertIn("cannot be read", self.logs[0])

    def test_default_file_is_in_the_cache_folder(self) -> None:
        feed = ClaudeUsageFeed(logger=lambda message: None)
        self.assertTrue(str(feed.path).endswith(os.path.join(".cache", "espdesktop-companion", "claude-usage.json"))
                        or "XDG_CACHE_HOME" in os.environ)


if __name__ == "__main__":
    unittest.main()
