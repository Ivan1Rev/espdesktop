"""Weather feed: the recorded Open-Meteo answer becomes a valid ``info.weather``.

The fixture is a real answer saved on 2026-12-02 at 17:15 local time in a UTC+4 place
(its coordinates and zone name were replaced with neutral ones before publishing).
Nothing here touches the network: the fetch is a fake or the recorded file."""
from __future__ import annotations

import copy
import io
import json
import os
import sys
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds import FeedError, fetch  # noqa: E402
from espdesktop_companion.feeds.weather import WeatherFeed, build_weather, request_url  # noqa: E402
from espdesktop_companion.protocol import Protocol  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / "fixtures" / "open_meteo_forecast.json"
UPDATED = 1796217300  # 2026-12-02 17:15 at UTC+4


def recorded() -> dict:
    return json.loads(FIXTURE.read_text(encoding="utf-8"))


def build(data: object, **options) -> dict:
    options.setdefault("label", "London")
    options.setdefault("unit", "C")
    options.setdefault("updated", UPDATED)
    return build_weather(data, **options)


class BuildWeatherTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.weather", {"generation": 1, **fields}), fields)
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.weather", fields), [])

    def test_recorded_answer(self) -> None:
        fields = build(recorded())
        self.assert_valid(fields)
        self.assertEqual(fields, {
            "updated": UPDATED,
            "location": "London",
            "unit": "C",
            "temp": 28,  # 28.1
            "feelsLike": 29,  # 29.2
            "code": 0,
            "isDay": True,
            "days": [
                {"offset": -1, "high": 31, "low": 24, "code": 0, "rain": 0},  # 30.8 / 24.1
                {"offset": 0, "high": 30, "low": 24, "code": 0, "rain": 0},  # 29.7 / 23.8
                {"offset": 1, "high": 30, "low": 25, "code": 0, "rain": 0},  # 29.8 / 24.5
            ],
            "hours": [
                {"time": 1796216400, "hour": 17, "temp": 28, "code": 0, "isDay": True},  # now
                {"time": 1796223600, "hour": 19, "temp": 27, "code": 0, "isDay": False},
                {"time": 1796230800, "hour": 21, "temp": 26, "code": 0, "isDay": False},
                {"time": 1796238000, "hour": 23, "temp": 26, "code": 0, "isDay": False},
                {"time": 1796245200, "hour": 1, "temp": 25, "code": 0, "isDay": False},  # tomorrow
                {"time": 1796252400, "hour": 3, "temp": 25, "code": 0, "isDay": False},
            ],
        })
        size = len(json.dumps({"protocol": 4, "type": "info.weather", "generation": 1, **fields},
                              separators=(",", ":")).encode("utf-8"))
        self.assertLess(size, 800)

    def test_times_are_real_instants_and_hours_are_the_locations_clock(self) -> None:
        fields = build(recorded())
        first = fields["hours"][0]
        # 17:00 at UTC+4 is 13:00 UTC on 2026-12-02.
        self.assertEqual(first["time"] % 86400, 13 * 3600)
        self.assertEqual([entry["time"] - first["time"] for entry in fields["hours"]],
                         [0, 7200, 14400, 21600, 28800, 36000])
        self.assertEqual([entry["hour"] for entry in fields["hours"]], [17, 19, 21, 23, 1, 3])
        # The same answer for a place west of Greenwich: same wall clock, later instants.
        data = recorded()
        data["utc_offset_seconds"] = -18000
        west = build(data)
        self.assertEqual(west["hours"][0]["hour"], 17)
        self.assertEqual(west["hours"][0]["time"] - first["time"], 14400 + 18000)

    def test_the_result_does_not_depend_on_this_computers_time_zone(self) -> None:
        expected = build(recorded())
        previous = os.environ.get("TZ")
        try:
            for zone in ("America/New_York", "Asia/Tokyo", "UTC"):
                os.environ["TZ"] = zone
                time.tzset()
                self.assertEqual(build(recorded()), expected, zone)
        finally:
            if previous is None:
                os.environ.pop("TZ", None)
            else:
                os.environ["TZ"] = previous
            time.tzset()

    def test_first_hour_carries_the_current_conditions(self) -> None:
        data = recorded()
        data["current"].update({"temperature_2m": 31.6, "weather_code": 95, "is_day": 0})
        fields = build(data)
        self.assertEqual(fields["hours"][0], {"time": 1796216400, "hour": 17, "temp": 32, "code": 95, "isDay": False})
        self.assertEqual((fields["temp"], fields["code"], fields["isDay"]), (32, 95, False))
        self.assertEqual(fields["hours"][1]["temp"], 27)  # the forecast for the later hours is untouched

    def test_fahrenheit_and_below_zero(self) -> None:
        data = recorded()
        data["current"].update({"temperature_2m": -4.4, "apparent_temperature": -17.5})
        data["daily"]["temperature_2m_max"] = [3.2, -1.5, 0.5]
        data["daily"]["temperature_2m_min"] = [-12.4, -15.5, -9.6]
        fields = build(data, unit="F")
        self.assert_valid(fields)
        self.assertEqual((fields["unit"], fields["temp"], fields["feelsLike"]), ("F", -4, -17))
        self.assertEqual([(day["high"], day["low"]) for day in fields["days"]], [(3, -12), (-1, -15), (1, -10)])

    def test_missing_rain_chance_is_left_out(self) -> None:
        data = recorded()
        data["daily"]["precipitation_probability_max"] = [None, 35, 60.4]
        fields = build(data)
        self.assert_valid(fields)
        self.assertNotIn("rain", fields["days"][0])
        self.assertEqual([day.get("rain") for day in fields["days"]], [None, 35, 60])
        del data["daily"]["precipitation_probability_max"]
        fields = build(data)
        self.assert_valid(fields)
        self.assertTrue(all("rain" not in day for day in fields["days"]))

    def test_missing_feels_like_uses_the_temperature(self) -> None:
        data = recorded()
        data["current"]["apparent_temperature"] = None
        self.assertEqual(build(data)["feelsLike"], 28)

    def test_days_are_matched_by_date_not_by_position(self) -> None:
        data = recorded()
        for name, values in data["daily"].items():
            data["daily"][name] = list(reversed(values)) + [values[0]]
        data["daily"]["time"][-1] = "2026-12-09"
        data["daily"]["temperature_2m_max"][-1] = 99
        fields = build(data)
        self.assertEqual([day["high"] for day in fields["days"]], [31, 30, 30])
        self.assertEqual([day["offset"] for day in fields["days"]], [-1, 0, 1])

    def test_hours_stop_where_the_forecast_ends_or_has_a_gap(self) -> None:
        data = recorded()
        index = data["hourly"]["time"].index("2026-12-02T23:00")
        data["hourly"]["temperature_2m"][index] = None
        fields = build(data)
        self.assert_valid(fields)
        self.assertEqual([entry["hour"] for entry in fields["hours"]], [17, 19, 21])
        data = recorded()
        end = data["hourly"]["time"].index("2026-12-02T22:00")  # the answer ends at 21:00
        for name in data["hourly"]:
            data["hourly"][name] = data["hourly"][name][:end]
        fields = build(data)
        self.assert_valid(fields)
        self.assertEqual([entry["hour"] for entry in fields["hours"]], [17, 19, 21])

    def test_a_broken_hourly_block_still_gives_the_rest(self) -> None:
        for change in (
            lambda data: data.pop("hourly"),
            lambda data: data.update(hourly=None),
            lambda data: data.update(hourly={"time": []}),
            lambda data: data["hourly"].pop("is_day"),
            lambda data: data["hourly"]["weather_code"].pop(),
            lambda data: data["hourly"]["time"].__setitem__(3, "not a time"),
        ):
            data = recorded()
            change(data)
            fields = build(data)
            self.assert_valid(fields)
            self.assertEqual(len(fields["hours"]), 1)
            self.assertEqual(len(fields["days"]), 3)

    def test_other_step_and_count(self) -> None:
        fields = build(recorded(), hour_step=1, hour_entries=4)
        self.assertEqual([entry["hour"] for entry in fields["hours"]], [17, 18, 19, 20])

    def test_out_of_range_values_are_clamped_into_the_contract(self) -> None:
        data = recorded()
        data["current"].update({"temperature_2m": 900, "weather_code": 250})
        data["daily"]["precipitation_probability_max"] = [140, -5, 50]
        fields = build(data)
        self.assert_valid(fields)
        self.assertEqual((fields["temp"], fields["code"]), (150, 99))
        self.assertEqual([day["rain"] for day in fields["days"]], [100, 0, 50])

    def test_answers_that_cannot_be_used_raise_a_readable_error(self) -> None:
        cases = {
            "not a forecast": lambda data: "text",
            "refused the request: Latitude must be in range": lambda data: {
                "error": True, "reason": "Latitude must be in range of -90 to 90°. Given: 125.0."},
            "no time zone offset": lambda data: {**data, "utc_offset_seconds": None},
            "no time zone offset ": lambda data: {**data, "utc_offset_seconds": 10 ** 9},
            "no current data": lambda data: {**data, "current": None},
            "unreadable time": lambda data: {**data, "current": {**data["current"], "time": "yesterday"}},
            "no current temperature": lambda data: {**data, "current": {**data["current"], "temperature_2m": None}},
            "no current weather code": lambda data: {**data, "current": {**data["current"], "weather_code": "x"}},
            "no daily data": lambda data: {**data, "daily": []},
            "no daily forecast": lambda data: {**data, "daily": {**data["daily"], "time": []}},
            "incomplete temperature_2m_max list": lambda data: {
                **data, "daily": {**data["daily"], "temperature_2m_max": [1, 2]}},
            "left out yesterday, today or tomorrow": lambda data: {
                **data, "daily": {key: values[1:] for key, values in data["daily"].items()}},
            "no daily low": lambda data: {
                **data, "daily": {**data["daily"], "temperature_2m_min": [None, 1, 2]}},
        }
        for expected, change in cases.items():
            with self.subTest(expected):
                with self.assertRaises(FeedError) as caught:
                    build(change(recorded()))
                self.assertIn(expected.strip(), str(caught.exception))

    def test_nothing_but_feed_errors_escape_for_odd_shapes(self) -> None:
        base = recorded()
        for path in (("current",), ("daily",), ("hourly",), ("current", "time"), ("daily", "time"),
                     ("daily", "weather_code"), ("hourly", "time"), ("utc_offset_seconds",)):
            for junk in (None, 5, "x", [], {}, [None], True):
                data = copy.deepcopy(base)
                target = data
                for key in path[:-1]:
                    target = target[key]
                target[path[-1]] = junk
                with self.subTest(path=path, junk=junk):
                    try:
                        fields = build(data)
                    except FeedError:
                        continue
                    self.assert_valid(fields)


class RequestTests(unittest.TestCase):
    def test_the_request_carries_only_the_forecast_question(self) -> None:
        url = request_url(51.5072, -0.1276, "C")
        parts = urlsplit(url)
        self.assertEqual((parts.scheme, parts.netloc, parts.path), ("https", "api.open-meteo.com", "/v1/forecast"))
        query = parse_qs(parts.query)
        self.assertEqual(query, {
            "latitude": ["51.51"],
            "longitude": ["-0.13"],
            "current": ["temperature_2m,apparent_temperature,weather_code,is_day"],
            "hourly": ["temperature_2m,weather_code,is_day"],
            "daily": ["temperature_2m_max,temperature_2m_min,weather_code,precipitation_probability_max"],
            "past_days": ["1"],
            "forecast_days": ["2"],
            "timezone": ["auto"],
        })
        self.assertEqual(parse_qs(urlsplit(request_url(-33.8688, 151.2093, "F")).query)["temperature_unit"],
                         ["fahrenheit"])

    def test_coordinates_are_rounded_to_about_a_kilometre(self) -> None:
        url = request_url(51.507249, -0.127583, "C")
        self.assertIn("latitude=51.51&", url)
        self.assertIn("longitude=-0.13&", url)
        self.assertNotIn("51.5072", url)


class WeatherFeedTests(unittest.TestCase):
    def feed(self, answers: list, **settings) -> tuple[WeatherFeed, list[str]]:
        urls: list[str] = []

        def fake_fetch(url: str) -> object:
            urls.append(url)
            answer = answers.pop(0) if len(answers) > 1 else answers[0]
            if isinstance(answer, BaseException):
                raise answer
            return answer

        feed = WeatherFeed(logger=lambda message: None, fetch=fake_fetch, wall=lambda: float(UPDATED) + 0.9)
        if settings:
            feed.configure({**WeatherFeed.DEFAULTS, **settings})
        return feed, urls

    def test_defaults(self) -> None:
        feed, urls = self.feed([recorded()])
        self.assertEqual(WeatherFeed.DEFAULTS, {"enabled": True, "label": "London", "latitude": 51.5072,
                                                "longitude": -0.1276, "unit": "C", "interval_seconds": 900})
        self.assertEqual((feed.kind, feed.message_type, feed.feature), ("weather", "info.weather", "info:weather"))
        self.assertEqual((feed.interval, feed.live), (900.0, False))
        fields = feed.collect()
        self.assertEqual((fields["location"], fields["unit"], fields["updated"]), ("London", "C", UPDATED))
        self.assertEqual(urls, [request_url(51.5072, -0.1276, "C")])

    def test_settings(self) -> None:
        feed, urls = self.feed([recorded()], label="  Zürich\tHB ", latitude=47.3779, longitude=8.5403,
                               unit="f", interval_seconds=1800)
        fields = feed.collect()
        self.assertEqual((fields["location"], fields["unit"]), ("Zürich HB", "F"))
        self.assertIn("latitude=47.38&longitude=8.54&", urls[0])
        self.assertIn("temperature_unit=fahrenheit", urls[0])
        self.assertEqual(feed.interval, 1800.0)

    def test_bad_settings_fall_back_or_are_clamped(self) -> None:
        feed, _ = self.feed([recorded()], label=None, latitude="north", longitude=1000, unit="kelvin",
                            interval_seconds=1)
        self.assertEqual((feed.latitude, feed.longitude, feed.unit), (51.5072, 180.0, "C"))
        self.assertEqual(feed.label, "51.51, 180.00")  # no usable name: the coordinates
        self.assertEqual(feed.interval, 60.0)  # never more often than once a minute
        feed.configure({"label": "x" * 200, "interval_seconds": 10 ** 9, "latitude": True})
        self.assertEqual(len(feed.label), 48)
        self.assertEqual(feed.interval, 86400.0)
        self.assertEqual(feed.latitude, 51.5072)
        feed.configure({})
        self.assertEqual((feed.label, feed.interval), ("51.51, -0.13", 900.0))

    def test_a_label_in_another_script_falls_back_to_the_coordinates(self) -> None:
        feed, _ = self.feed([recorded()], label="دبي")
        self.assertEqual(feed.collect()["location"], "51.51, -0.13")

    def test_fetch_failures_and_bad_answers_raise(self) -> None:
        feed, _ = self.feed([FeedError("could not reach api.open-meteo.com (timed out)")])
        with self.assertRaises(FeedError):
            feed.collect()
        feed, _ = self.feed([{"error": True, "reason": "too many requests"}])
        with self.assertRaisesRegex(FeedError, "too many requests"):
            feed.collect()

    def test_refresh_is_left_to_the_manager(self) -> None:
        feed, _ = self.feed([recorded()])
        self.assertIsNone(feed.handle_action("refresh", (), False))
        self.assertEqual(feed.refresh_gap, 30.0)


class FakeResponse:
    def __init__(self, body: bytes, status: int = 200, chunk: int | None = None) -> None:
        self._body = io.BytesIO(body)
        self.status = status
        self._chunk = chunk
        self.closed = False

    def read1(self, size: int) -> bytes:
        return self._body.read(min(size, self._chunk) if self._chunk else size)

    def close(self) -> None:
        self.closed = True


class FetchTests(unittest.TestCase):
    URL = "https://api.open-meteo.com/v1/forecast?latitude=51.51"

    def test_get_json_sends_a_plain_request(self) -> None:
        seen = {}
        response = FakeResponse(b'{"ok": true}')

        def opener(request, timeout):
            seen["url"] = request.full_url
            seen["method"] = request.get_method()
            seen["headers"] = dict(request.header_items())
            seen["timeout"] = timeout
            return response

        self.assertEqual(fetch.get_json(self.URL, opener=opener, timeout=7.0), {"ok": True})
        self.assertEqual((seen["url"], seen["method"], seen["timeout"]), (self.URL, "GET", 7.0))
        # Nothing that identifies the user or the project: a generic agent and an accept header only.
        self.assertEqual(seen["headers"], {"User-agent": "weather-widget/1.0", "Accept": "application/json"})
        self.assertTrue(response.closed)

    def test_only_plain_https_addresses_are_fetched(self) -> None:
        def opener(request, timeout):
            raise AssertionError("must not be opened")

        for url in ("http://api.open-meteo.com/v1/forecast", "file:///etc/passwd", "ftp://example.com/x",
                    "https://user:secret@example.com/", "https:///nohost", "api.open-meteo.com/v1"):
            with self.subTest(url), self.assertRaises(FeedError):
                fetch.get_bytes(url, opener=opener)

    def test_errors_become_feed_errors(self) -> None:
        def failing(error):
            def opener(request, timeout):
                raise error
            return opener

        cases = [
            (urllib.error.HTTPError(self.URL, 429, "Too Many Requests", None, None), "answered HTTP 429"),
            (urllib.error.URLError("Name or service not known"), "could not reach api.open-meteo.com"),
            (TimeoutError("timed out"), "could not reach api.open-meteo.com"),
            (ConnectionResetError("reset"), "could not reach api.open-meteo.com"),
        ]
        for error, text in cases:
            with self.subTest(text), self.assertRaisesRegex(FeedError, text):
                fetch.get_bytes(self.URL, opener=failing(error))
        with self.assertRaisesRegex(FeedError, "answered HTTP 503"):
            fetch.get_bytes(self.URL, opener=lambda request, timeout: FakeResponse(b"busy", status=503))
        with self.assertRaisesRegex(FeedError, "did not answer with JSON"):
            fetch.get_json(self.URL, opener=lambda request, timeout: FakeResponse(b"<html>"))
        with self.assertRaisesRegex(FeedError, "did not answer with JSON"):
            fetch.get_json(self.URL, opener=lambda request, timeout: FakeResponse(b"\xff\xfe"))

    def test_an_oversized_answer_is_cut_off(self) -> None:
        response = FakeResponse(b"x" * 5000, chunk=100)
        with self.assertRaisesRegex(FeedError, "more than 1000 bytes"):
            fetch.get_bytes(self.URL, opener=lambda request, timeout: response, max_bytes=1000)
        self.assertTrue(response.closed)

    def test_a_trickling_answer_is_given_up_after_the_time_limit(self) -> None:
        ticks = iter(range(0, 10_000))
        response = FakeResponse(b"x" * 5000, chunk=1)  # one byte per read, one second each
        with self.assertRaisesRegex(FeedError, "within 10 s"):
            fetch.get_bytes(self.URL, opener=lambda request, timeout: response, timeout=10.0,
                            clock=lambda: float(next(ticks)))
        self.assertTrue(response.closed)

    def test_redirects_away_from_https_are_refused(self) -> None:
        handler = fetch._HttpsOnlyRedirects()
        request = urllib.request.Request(self.URL)
        with self.assertRaises(urllib.error.HTTPError) as refused:
            handler.redirect_request(request, None, 302, "Found", {}, "http://example.com/elsewhere")
        refused.exception.close()
        allowed = handler.redirect_request(request, None, 302, "Found", {}, "https://example.com/elsewhere")
        self.assertEqual(allowed.full_url, "https://example.com/elsewhere")

    def test_the_module_does_not_shadow_the_standard_http_package(self) -> None:
        import http.client  # noqa: F401 - must still be the standard library
        self.assertFalse((Path(fetch.__file__).parent / "http.py").exists())


if __name__ == "__main__":
    unittest.main()
