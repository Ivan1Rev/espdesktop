"""The info feed contract: six ``info.<kind>`` messages in companion_capabilities.json.

Checks the declared messages, the shared valid/invalid fixtures, that every
message fits one text frame in the worst case, that the contract stays inside
what the firmware's code generator can turn into a C++ decoder, and the
feature and request formats."""
from __future__ import annotations

import json
import sys
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds import base  # noqa: E402
from espdesktop_companion.now_playing import parse_session_features  # noqa: E402
from espdesktop_companion.protocol import Protocol  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / "fixtures" / "info_feed_messages.json"
GENERATOR = ROOT / "scripts" / "companion_protocol_codegen.py"

# Largest any info message may ever get: "well under" the 16 384-byte text frame.
SIZE_BUDGET = 12000
LONGEST_NUMBER = 24  # characters of the longest float text, e.g. -1.2345678901234567e-300
EXAMPLES = {
    "weather": "info weather",
    "calendar": "info calendar",
    "claude_usage": "info claude usage",
    "perf": "info perf",
    "trading": "info trading",
    "display": "info display",
}


def encoded(message: dict) -> bytes:
    return json.dumps(message, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def value_bound(rule: dict, string_factor: int) -> int:
    """Most bytes the JSON text of a valid value can take."""
    kind = rule["type"]
    if kind == "string":
        return 2 + string_factor * rule["maxLength"]
    if kind == "integer":
        return max(len(str(rule["minimum"])), len(str(rule["maximum"])))
    if kind == "number":
        return LONGEST_NUMBER
    if kind == "boolean":
        return len("false")
    if kind == "array":
        count = rule["maxItems"]
        return 2 + count * value_bound(rule["items"], string_factor) + max(0, count - 1)
    if kind == "object":
        return fields_bound(rule["fields"], string_factor)
    raise AssertionError(f"unknown type {kind}")


def fields_bound(fields: dict, string_factor: int) -> int:
    parts = [len(json.dumps(name)) + 1 + value_bound(rule, string_factor) for name, rule in fields.items()]
    return 2 + sum(parts) + max(0, len(parts) - 1)


def message_bound(rule: dict, string_factor: int) -> int:
    """Most bytes a valid message of this type can take as a text frame.

    ``string_factor`` is the bytes one string byte can become: 6 for a control
    character (``\\u0001``), 2 for a quote or backslash."""
    head = len('{"protocol":4,"type":' + json.dumps(rule["id"]) + ",")
    return head + fields_bound(rule["fields"], string_factor) - 1


def fullest(rule: dict, character: str) -> object:
    """A valid value that is as long as the rule allows."""
    kind = rule["type"]
    if kind == "string":
        if "enum" in rule:
            return max(rule["enum"], key=len)
        return character * (rule["maxLength"] // len(character.encode("utf-8")))
    if kind == "integer":
        return rule["maximum"] if len(str(rule["maximum"])) >= len(str(rule["minimum"])) else rule["minimum"]
    if kind == "number":
        return rule["minimum"] + 0.000001 if rule["minimum"] < 0 else rule["maximum"] - 0.000001
    if kind == "boolean":
        return False
    if kind == "array":
        return [fullest(rule["items"], character) for _ in range(rule["maxItems"])]
    return {name: fullest(child, character) for name, child in rule["fields"].items()}


class InfoContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()
        cls.fixtures = json.loads(FIXTURES.read_text(encoding="utf-8"))
        cls.rules = {kind: cls.protocol.messages.get(f"info.{kind}") for kind in feeds.KINDS}

    def test_every_kind_has_its_message(self) -> None:
        declared = sorted(name for name in self.protocol.messages if name.startswith("info."))
        self.assertEqual(declared, sorted(f"info.{kind}" for kind in feeds.KINDS))
        for kind, rule in self.rules.items():
            with self.subTest(kind):
                self.assertEqual(rule["direction"], "mac_to_panel")
                self.assertEqual(rule["states"], ["connected"])
                self.assertEqual(rule["authorization"], "session")
                generation = rule["fields"]["generation"]
                self.assertEqual((generation["type"], generation["minimum"], generation["maximum"]),
                                 ("integer", 1, 4294967295))
                self.assertNotIn("optional", generation)

    def test_the_stock_messages_are_untouched(self) -> None:
        # now_playing.lyrics is the fork's lyrics message (V2 phase P5), not a stock one.
        stock = [name for name in self.protocol.messages
                 if not name.startswith("info.") and name != "now_playing.lyrics"]
        self.assertEqual(len(stock), 35)
        self.assertIn("system_metrics", stock)
        self.assertIn("now_playing", stock)

    def test_shared_fixtures(self) -> None:
        self.assertGreaterEqual(len(self.fixtures), 90)
        names = [entry["name"] for entry in self.fixtures]
        self.assertEqual(len(names), len(set(names)))
        for entry in self.fixtures:
            with self.subTest(entry["name"]):
                self.assertEqual(
                    self.protocol.validate(entry["message"], entry["direction"], entry["state"]),
                    entry["valid"],
                )

    def test_every_kind_has_a_realistic_example_without_undeclared_fields(self) -> None:
        by_name = {entry["name"]: entry for entry in self.fixtures}
        for kind, name in EXAMPLES.items():
            with self.subTest(kind):
                entry = by_name[name]
                self.assertTrue(entry["valid"])
                message = dict(entry["message"])
                self.assertEqual(message.pop("type"), f"info.{kind}")
                message.pop("protocol")
                self.assertTrue(feeds.contract_accepts(self.protocol, f"info.{kind}", message))
                self.assertEqual(feeds.undeclared_fields(self.protocol, f"info.{kind}", message), [])
                self.assertLess(len(encoded(entry["message"])), 2100)

    def test_undeclared_fields_are_found(self) -> None:
        self.assertEqual(
            feeds.undeclared_fields(self.protocol, "info.weather", {"temp": 1, "feelslike": 2,
                                                                     "days": [{"offset": 0, "hi": 3}]}),
            ["feelslike", "days[0].hi"],
        )
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.nope", {}), ["info.nope"])

    def test_no_valid_message_can_outgrow_a_text_frame(self) -> None:
        frame = self.protocol.maximum_text_frame_bytes
        self.assertEqual(frame, 16384)
        for kind, rule in self.rules.items():
            with self.subTest(kind):
                absolute = message_bound(rule, 6)
                without_control_characters = message_bound(rule, 2)
                self.assertLess(absolute, SIZE_BUDGET, f"info.{kind} could reach {absolute} bytes")
                self.assertLessEqual(without_control_characters, absolute)
                # The bound is real: full messages validate, fit, and never exceed it.
                for character, limit in (("\x01", absolute), ('"', without_control_characters),
                                         ("é", without_control_characters)):
                    message = self.protocol.message(
                        f"info.{kind}",
                        **{name: fullest(child, character) for name, child in rule["fields"].items()},
                    )
                    self.assertTrue(self.protocol.validate(message, "mac_to_panel", "connected"), character)
                    self.assertTrue(self.protocol.encoded_length_ok(message))
                    self.assertLessEqual(len(encoded(message)), limit, repr(character))

    def test_strings_full_of_control_characters_reach_the_bound(self) -> None:
        # calendar has no "number" fields, so its fullest message is exactly the bound.
        rule = self.rules["calendar"]
        message = self.protocol.message(
            "info.calendar", **{name: fullest(child, "\x01") for name, child in rule["fields"].items()}
        )
        self.assertEqual(len(encoded(message)), message_bound(rule, 6))

    def test_signed_values_are_numbers_and_the_rest_is_what_the_generator_handles(self) -> None:
        """The firmware decodes ``integer`` as uint32_t and only knows scalars, arrays of
        scalars and arrays of flat objects."""
        scalars = {"string", "integer", "number", "boolean"}
        for kind, rule in self.rules.items():
            for name, field in rule["fields"].items():
                with self.subTest(f"{kind}.{name}"):
                    if field["type"] == "integer":
                        self.assertGreaterEqual(field["minimum"], 0)
                        self.assertLessEqual(field["maximum"], 4294967295)
                    if field["type"] == "array":
                        self.assertLessEqual(field["maxItems"], 256)
                        items = field["items"]
                        if items["type"] == "object":
                            for child_name, child in items["fields"].items():
                                self.assertIn(child["type"], scalars, child_name)
                                if child["type"] == "integer":
                                    self.assertGreaterEqual(child["minimum"], 0)
                        else:
                            self.assertIn(items["type"], scalars)
                    else:
                        self.assertIn(field["type"], scalars)

    @unittest.skipUnless(GENERATOR.is_file(), "the firmware code generator is not in this checkout")
    def test_the_firmware_code_generator_accepts_the_contract(self) -> None:
        # Loaded from its text so no bytecode file is written next to the script.
        module = types.ModuleType("companion_protocol_codegen")
        exec(compile(GENERATOR.read_text(encoding="utf-8"), str(GENERATOR), "exec"), module.__dict__)  # noqa: S102
        data = json.loads((ROOT / "product" / "v2" / "companion_capabilities.json").read_text(encoding="utf-8"))
        module.validate_contract(data)
        header = module.cpp(data)
        module.swift(data)
        for struct in ("InfoWeather", "InfoWeatherDaysItem", "InfoWeatherHoursItem", "InfoCalendar",
                       "InfoCalendarEventsItem", "InfoClaudeUsage", "InfoPerf", "InfoTrading",
                       "InfoTradingSymbolsItem", "InfoTradingCandlesItem", "InfoDisplay"):
            self.assertIn(f"struct {struct} {{", header)
        self.assertIn('if (type == "info.weather") {', header)
        self.assertIn("double offset{};", header)  # signed: not uint32_t
        self.assertIn("std::optional<uint32_t> rain{};", header)


class FeatureAndActionFormatTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def test_info_features_are_read_from_auth_accepted(self) -> None:
        message = {"type": "auth.accepted", "capabilityVersion": 24,
                   "features": ["now_playing_popup"] + [f"info:{kind}" for kind in feeds.KINDS]}
        self.assertEqual(feeds.parse_info_features(message), frozenset(feeds.KINDS))
        self.assertTrue(self.protocol.validate({"protocol": 4, **message}, "panel_to_mac", "authenticating"))
        # The Spotify pop-up reads the same list and is not disturbed by the new entries.
        self.assertTrue(parse_session_features(message).popup)
        self.assertLessEqual(len(message["features"]), base.MAX_FEATURES)
        self.assertTrue(all(len(item) <= base.MAX_FEATURE_BYTES for item in message["features"]))

    def test_stock_and_malformed_feature_lists_ask_for_nothing(self) -> None:
        for message in (
            {},
            {"features": None},
            {"features": "info:weather"},
            {"features": ["now_playing_popup"]},
            {"features": ["info:", "info:Weather", "info:weather!", "info: weather", "INFO:weather", 7, None,
                          "weather", "info.weather", "info:" + "w" * 25]},
            {"features": [f"info:kind{index}" for index in range(17)]},  # over the declared 16
            None,
            ["info:weather"],
        ):
            with self.subTest(repr(message)[:60]):
                self.assertEqual(feeds.parse_info_features(message), frozenset())

    def test_unknown_kinds_are_reported_but_harmless(self) -> None:
        self.assertEqual(feeds.parse_info_features({"features": ["info:weather", "info:future_kind"]}),
                         frozenset({"weather", "future_kind"}))

    def test_request_ids(self) -> None:
        self.assertEqual(feeds.parse_action("info.weather.refresh"), ("weather", "refresh", ()))
        self.assertEqual(feeds.parse_action("info.calendar.month.202701"), ("calendar", "month", ("202701",)))
        self.assertEqual(feeds.parse_action("info.trading.symbol.11"), ("trading", "symbol", ("11",)))
        self.assertEqual(feeds.parse_action("info.trading.tf.7"), ("trading", "tf", ("7",)))
        self.assertEqual(feeds.parse_action("info.claude_usage.refresh"), ("claude_usage", "refresh", ()))
        self.assertEqual(feeds.parse_action("info.x.y.a.b-c.d_e.f"), ("x", "y", ("a", "b-c", "d_e", "f")))
        for bad in ("info.weather", "info..refresh", "info.weather.", "info.Weather.refresh", "weather.refresh",
                    "spotify.next", "info.weather.refresh.", "info.weather.refresh..1", "info.weather.re fresh",
                    "info.weather.refresh.a.b.c.d.e", "info.weather.refresh." + "9" * 33, "", None, 5,
                    "info.weather.refresh\n", "x" * 200):
            with self.subTest(repr(bad)[:40]):
                self.assertIsNone(feeds.parse_action(bad))

    def test_requests_travel_as_ordinary_action_invoke_messages(self) -> None:
        for action_id in ("info.weather.refresh", "info.calendar.month.999912", "info.trading.symbol.11",
                          "info.trading.tf.7", "info.claude_usage.refresh", "info.perf.refresh",
                          "info.display.refresh"):
            with self.subTest(action_id):
                self.assertLessEqual(len(action_id), base.MAX_ACTION_BYTES)
                self.assertIsNotNone(feeds.parse_action(action_id))
                message = self.protocol.message("action.invoke", requestId="in-1", kind="action",
                                                actionId=action_id)
                self.assertTrue(self.protocol.validate(message, "panel_to_mac", "connected"))

    def test_index_arguments(self) -> None:
        self.assertEqual(base.index_argument(("3",), 12), 3)
        self.assertEqual(base.index_argument(("0",), 1), 0)
        for args, count in ((("12",), 12), ((), 12), (("1", "2"), 12), (("-1",), 12), (("x",), 12),
                            (("1.5",), 12), (("99999",), 100000), (("٣",), 12)):
            with self.subTest(args):
                self.assertIsNone(base.index_argument(args, count))

    def test_answers_are_valid_action_results(self) -> None:
        for status in sorted(base.ACTION_STATUSES):
            message = self.protocol.message("action.result", requestId="in-1", status=status)
            self.assertTrue(self.protocol.validate(message, "mac_to_panel", "connected"), status)


class ValueHelperTests(unittest.TestCase):
    def test_whole_rounds_halves_up_and_clamps(self) -> None:
        self.assertEqual(base.whole(24.5, -150, 150), 25)
        self.assertEqual(base.whole(25.5, -150, 150), 26)
        self.assertEqual(base.whole(-0.5, -150, 150), 0)
        self.assertEqual(base.whole(-4.6, -150, 150), -5)
        self.assertEqual(base.whole(999, 0, 100), 100)
        self.assertEqual(base.whole(-3, 0, 100), 0)
        self.assertEqual(base.whole(7, 0, 100), 7)
        for value in (None, "5", True, float("nan"), float("inf"), [1]):
            self.assertIsNone(base.whole(value, 0, 100))

    def test_percent(self) -> None:
        self.assertEqual(base.percent(1, 3), 33)
        self.assertEqual(base.percent(5, 4), 100)
        self.assertIsNone(base.percent(1, 0))

    def test_latin_text(self) -> None:
        self.assertEqual(base.latin_text("  Canary \n Wharf\t", 48), "Canary Wharf")
        self.assertEqual(base.latin_text("São Paulo – Zürich", 48), "São Paulo – Zürich")
        self.assertEqual(base.latin_text("Hà Nội", 48), "Hà Noi")  # letters beyond Latin Extended-B lose their marks
        self.assertEqual(base.latin_text("東京 Tokyo", 48), "?? Tokyo")
        self.assertEqual(base.latin_text("دبي", 48, "Weather"), "Weather")  # nothing readable left: the fallback
        self.assertEqual(base.latin_text("Why?", 48, "Weather"), "Why?")
        self.assertEqual(base.latin_text("?", 48, "Weather"), "?")
        self.assertEqual(base.latin_text("a\x00b\x1fc\x7f", 48), "a b c")
        self.assertEqual(base.latin_text("", 48, "fallback"), "fallback")
        self.assertEqual(base.latin_text(None, 48, "fallback"), "fallback")
        self.assertEqual(base.latin_text("é" * 40, 48), "é" * 24)  # 48 bytes, never half a character
        self.assertLessEqual(len(base.latin_text("x" * 500, 48).encode("utf-8")), 48)
        self.assertEqual(base.latin_text("bad \ud800 surrogate", 48), "bad ? surrogate")


if __name__ == "__main__":
    unittest.main()
