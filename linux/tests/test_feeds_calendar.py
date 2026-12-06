"""Calendar feed: iCalendar parsing, repeating events, the month grid and the secret links.

fixtures/sample_calendar.ics is written in Google Calendar's export format (no
real calendar was available): a zoned event with an alarm, all-day and
multi-day events, a weekly rule with UNTIL, EXDATE, a moved and a cancelled
occurrence, a monthly all-day rule with COUNT, a UTC event with escapes, a
cancelled event, a floating daily rule with DURATION, a folded line and a title
in another script. The tests run in the Europe/London time zone."""
from __future__ import annotations

import json
import os
import sys
import tempfile
import time
import unittest
from datetime import date, datetime, timezone
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from feeds_support import Harness, contract_validator  # noqa: E402

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds import FeedError  # noqa: E402
from espdesktop_companion.feeds import calendar as calendar_feed  # noqa: E402
from espdesktop_companion.feeds.calendar import (  # noqa: E402
    CalendarFeed,
    parse_calendar,
    parse_duration,
    parse_line,
    source_hash,
    unfold,
)
from espdesktop_companion.protocol import Protocol  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / "fixtures" / "sample_calendar.ics"
SECRET = "https://calendar.google.com/calendar/ical/someone%40gmail.com/private-0123456789abcdef/basic.ics"
_SAVED_TZ = os.environ.get("TZ")


def setUpModule() -> None:
    os.environ["TZ"] = "Europe/London"
    time.tzset()


def tearDownModule() -> None:
    if _SAVED_TZ is None:
        os.environ.pop("TZ", None)
    else:
        os.environ["TZ"] = _SAVED_TZ
    time.tzset()


def london(*parts: int) -> int:
    return int(datetime(*parts).timestamp())  # naive = local = Europe/London here


def ics_bytes() -> bytes:
    return FIXTURE.read_bytes()


class Clock:
    def __init__(self, wall: float) -> None:
        self.wall = wall
        self.mono = 5000.0

    def time(self) -> float:
        return self.wall

    def monotonic(self) -> float:
        return self.mono

    def advance(self, seconds: float) -> None:
        self.wall += seconds
        self.mono += seconds


class FetchRecorder:
    def __init__(self, *answers: object) -> None:
        self.answers = list(answers)
        self.urls: list[str] = []

    def __call__(self, url: str) -> bytes:
        self.urls.append(url)
        result = self.answers.pop(0) if len(self.answers) > 1 else self.answers[0]
        if isinstance(result, BaseException):
            raise result
        return result


class ParsingTests(unittest.TestCase):
    def test_lines(self) -> None:
        self.assertEqual(unfold("A:1\r\n B\r\n\tC\r\nD:2\r\n"), ["A:1BC", "D:2"])
        self.assertEqual(parse_line('DTSTART;TZID="Europe/London":20261202T100000'),
                         ("DTSTART", {"TZID": "Europe/London"}, "20261202T100000"))
        self.assertEqual(parse_line('ATTENDEE;CN="A: B";ROLE=X:mailto:a@b'),
                         ("ATTENDEE", {"CN": "A: B", "ROLE": "X"}, "mailto:a@b"))
        self.assertIsNone(parse_line("no colon here"))

    def test_durations(self) -> None:
        self.assertEqual(parse_duration("PT45M").total_seconds(), 2700)
        self.assertEqual(parse_duration("P1DT2H").total_seconds(), 93600)
        self.assertEqual(parse_duration("P2W").days, 14)
        self.assertIsNone(parse_duration("P"))
        self.assertIsNone(parse_duration("junk"))

    def test_events_of_the_fixture(self) -> None:
        events = parse_calendar(ics_bytes().decode("utf-8"))
        self.assertEqual(len(events), 12)
        dentist = events[0]
        self.assertEqual((dentist.summary, dentist.uid), ("Dentist", "dentist-1@google.com"))  # not the alarm's
        self.assertEqual(str(dentist.start.tzinfo), "Europe/London")
        self.assertTrue(events[1].all_day)
        call = next(event for event in events if event.uid == "call@google.com")
        self.assertEqual(call.summary, "Call, notes second line")
        self.assertEqual(call.start.tzinfo, timezone.utc)
        lunch = next(event for event in events if event.uid == "lunch@google.com")
        self.assertIn("folded by the exporter", lunch.summary)
        course = next(event for event in events if event.uid == "course@google.com")
        self.assertIsNone(course.start.tzinfo)  # floating: this computer's time


class FeedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def setUp(self) -> None:
        self.clock = Clock(london(2026, 12, 2, 9, 0))
        self.logs: list[str] = []
        self.fetch = FetchRecorder(ics_bytes())
        self.feed = CalendarFeed(logger=self.logs.append, fetch=self.fetch, wall=self.clock.time,
                                 clock=self.clock.monotonic)

    def configure(self, *urls: str, **extra) -> None:
        self.feed.configure({**CalendarFeed.DEFAULTS, "ics_urls": list(urls), **extra})

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.calendar", {"generation": 1, **fields}), fields)
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.calendar", fields), [])
        size = len(json.dumps({"protocol": 4, "type": "info.calendar", "generation": 4294967295, **fields},
                              ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
        self.assertLess(size, 1540)  # the contract's ceiling without control characters

    def test_no_link_gives_the_month_without_events(self) -> None:
        fields = self.feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {"updated": int(self.clock.wall), "today": 20261202, "month": 202612,
                                  "eventDays": [], "events": [], "calendars": 0})
        self.assertEqual(self.fetch.urls, [])
        self.clock.advance(120)
        self.assertEqual(self.feed.collect()["updated"], fields["updated"])  # nothing new to send

    def test_the_current_month(self) -> None:
        self.configure(SECRET)
        fields = self.feed.collect()
        self.assert_valid(fields)
        self.assertEqual((fields["today"], fields["month"], fields["calendars"]), (20261202, 202612, 1))
        # 1 rent; 2 dentist + gym; 3 call; 7/9/11 course; gym Mondays/Wednesdays without the 9th (EXDATE),
        # the 14th (moved to the 15th) and the 16th (cancelled); 18 lunch; 25 Christmas; 28-31 trip.
        self.assertEqual(fields["eventDays"], [1, 2, 3, 7, 9, 11, 15, 18, 21, 23, 25, 28, 29, 30, 31])
        self.assertEqual(fields["events"], [
            {"title": "Dentist", "date": 20261202, "start": london(2026, 12, 2, 10), "end": london(2026, 12, 2, 11),
             "allDay": False, "color": 0},
            {"title": "Gym", "date": 20261202, "start": london(2026, 12, 2, 18), "end": london(2026, 12, 2, 19),
             "allDay": False, "color": 0},
            {"title": "Call, notes second line", "date": 20261203, "start": london(2026, 12, 3, 14, 30),
             "end": london(2026, 12, 3, 15), "allDay": False, "color": 0},
            {"title": "Café course", "date": 20261207, "start": london(2026, 12, 7, 7),
             "end": london(2026, 12, 7, 7, 45), "allDay": False, "color": 0},
            {"title": "Gym", "date": 20261207, "start": london(2026, 12, 7, 18), "end": london(2026, 12, 7, 19),
             "allDay": False, "color": 0},
            {"title": "Café course", "date": 20261209, "start": london(2026, 12, 9, 7),
             "end": london(2026, 12, 9, 7, 45), "allDay": False, "color": 0},
        ])
        self.assertEqual(fields["updated"], int(self.clock.wall))
        self.assertEqual(self.fetch.urls, [SECRET])

    def test_events_that_ended_are_not_listed(self) -> None:
        self.configure(SECRET)
        self.clock.advance(3 * 3600)  # 12:00, the dentist is over
        titles = [event["title"] for event in self.feed.collect()["events"]]
        self.assertEqual(titles[0], "Gym")

    def test_moved_and_all_day_events_later_in_the_month(self) -> None:
        self.configure(SECRET)
        self.clock.advance(12 * 86400)  # 14 December 09:00
        events = self.feed.collect()["events"]
        self.assertEqual(events[0]["title"], "Gym (moved)")
        self.assertEqual(events[0]["start"], london(2026, 12, 15, 19))
        self.clock.advance(10 * 86400)  # 24 December
        events = self.feed.collect()["events"]
        self.assertEqual(events[0], {"title": "Christmas", "date": 20261225, "start": london(2026, 12, 25),
                                     "end": london(2026, 12, 26), "allDay": True, "color": 0})
        self.assertEqual([event["title"] for event in events[:3]], ["Christmas", "Trip", "Gym"])
        self.assertEqual(events[1], {"title": "Trip", "date": 20261228, "start": london(2026, 12, 28),
                                     "end": london(2027, 1, 1), "allDay": True, "color": 0})

    def test_another_month_on_request_then_back(self) -> None:
        self.configure(SECRET)
        self.assertEqual(self.feed.handle_action("month", ("202701",), False), "performed")
        fields = self.feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields["month"], 202701)
        self.assertEqual(fields["eventDays"], [1, 4, 5, 6, 11, 13, 18, 20, 25, 27])  # gym ends with January
        self.assertEqual([event["title"] for event in fields["events"]][:3], ["Rent", "Gym", "Event"])
        self.assertEqual(fields["events"][0]["allDay"], True)
        self.clock.advance(599)
        self.assertEqual(self.feed.collect()["month"], 202701)
        self.clock.advance(2)
        self.assertEqual(self.feed.collect()["month"], 202612)

    def test_month_requests(self) -> None:
        self.assertEqual(self.feed.handle_action("month", ("202702",), False), "performed")
        for args in (("202713",), ("202700",), ("196912",), ("20270",), (), ("202701", "1"), ("abcdef",)):
            with self.subTest(args=args):
                self.assertEqual(self.feed.handle_action("month", args, False), "not_found")
        self.assertIsNone(self.feed.handle_action("week", (), False))
        fields = self.feed.collect()
        self.assertEqual((fields["month"], fields["eventDays"], fields["events"]), (202702, [], []))

    def test_rent_stops_after_its_count(self) -> None:
        self.configure(SECRET)
        self.feed.handle_action("month", ("202706",), False)
        self.assertNotIn(1, self.feed.collect()["eventDays"])  # COUNT=12 from June 2026 ends in May 2027
        self.feed.handle_action("month", ("202705",), False)
        self.assertIn(1, self.feed.collect()["eventDays"])

    def test_fetch_at_most_every_interval_and_keep_the_last_good_copy(self) -> None:
        self.fetch = FetchRecorder(ics_bytes(), FeedError("calendar.google.com answered HTTP 500"))
        self.feed = CalendarFeed(logger=self.logs.append, fetch=self.fetch, wall=self.clock.time,
                                 clock=self.clock.monotonic)
        self.configure(SECRET, interval_seconds=60)  # raised to the 15-minute floor
        first = self.feed.collect()
        self.clock.advance(600)
        self.feed.collect()
        self.assertEqual(len(self.fetch.urls), 1)
        self.clock.advance(300)
        again = self.feed.collect()  # the fetch fails: the last good copy is used
        self.assertEqual(len(self.fetch.urls), 2)
        self.assertEqual(again["eventDays"], first["eventDays"])
        self.assertEqual(again["updated"], first["updated"])
        self.assertEqual(len([line for line in self.logs if "could not be read" in line]), 1)
        self.clock.advance(60)
        self.feed.collect()
        self.assertEqual(len(self.fetch.urls), 2)  # a failed fetch is retried later, not at once

    def test_a_link_that_never_worked_is_an_error(self) -> None:
        self.fetch.answers = [FeedError("could not reach calendar.google.com (timed out)")]
        self.configure(SECRET)
        with self.assertRaisesRegex(FeedError, "no calendar could be read"):
            self.feed.collect()

    def test_the_secret_link_never_reaches_the_log(self) -> None:
        self.fetch.answers = [b"<html>not a calendar</html>"]
        self.configure(SECRET, "relative/path.ics", "http://insecure.example/cal.ics")
        with self.assertRaises(FeedError):
            self.feed.collect()
        self.assertEqual(len(self.logs), 3)
        text = "\n".join(self.logs)
        for secret in ("private-0123456789abcdef", "someone", "insecure.example", "relative/path"):
            self.assertNotIn(secret, text)
        self.assertIn(source_hash(SECRET), text)
        self.assertIn("not an iCalendar file", text)
        self.assertIn("neither an https link nor a file path", text)

    def test_webcal_links_are_fetched_over_https(self) -> None:
        self.configure("webcal://example.org/calendar.ics")
        self.feed.collect()
        self.assertEqual(self.fetch.urls, ["https://example.org/calendar.ics"])

    def test_local_file_and_colours_per_calendar(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            second = Path(folder) / "work.ics"
            second.write_text("BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:w\r\nDTSTART:20261202T120000Z\r\n"
                              "DTEND:20261202T130000Z\r\nSUMMARY:Review\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
            self.configure(SECRET, "file://" + str(second))
            fields = self.feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields["calendars"], 2)
        review = next(event for event in fields["events"] if event["title"] == "Review")
        self.assertEqual(review["color"], 1)
        self.assertEqual(fields["events"][0]["color"], 0)

    def test_without_dateutil_repeating_events_show_their_first_time(self) -> None:
        self.configure(SECRET)
        with mock.patch.object(calendar_feed, "_rrulestr", None), mock.patch.object(calendar_feed, "_rruleset", None):
            fields = self.feed.collect()
        self.assert_valid(fields)
        # Gym, rent and the course only at their first time (2 November, 1 June, 7 December).
        self.assertEqual(fields["eventDays"], [2, 3, 7, 15, 18, 25, 28, 29, 30, 31])
        self.assertEqual(len([line for line in self.logs if "python-dateutil" in line]), 1)

    def test_an_unreadable_rule_shows_the_first_time(self) -> None:
        text = ("BEGIN:VCALENDAR\nBEGIN:VEVENT\nUID:x\nDTSTART:20261203T100000Z\nRRULE:FREQ=NEVER\n"
                "SUMMARY:Odd\nEND:VEVENT\nEND:VCALENDAR\n")
        self.fetch.answers = [text.encode()]
        self.configure(SECRET)
        fields = self.feed.collect()
        self.assertEqual(fields["eventDays"], [3])
        self.assertTrue(any("not understood" in line for line in self.logs))

    def test_a_daily_rule_from_long_ago_and_date_until(self) -> None:
        text = ("BEGIN:VCALENDAR\nBEGIN:VEVENT\nUID:d\nDTSTART;TZID=America/New_York:20100101T080000\n"
                "DTEND;TZID=America/New_York:20100101T083000\nRRULE:FREQ=DAILY;UNTIL=20261205\nSUMMARY:Walk\n"
                "END:VEVENT\nBEGIN:VEVENT\nUID:e\nDTSTART;VALUE=DATE:20261201\nRRULE:FREQ=WEEKLY;UNTIL=20261215T000000Z\n"
                "SUMMARY:Bins\nEND:VEVENT\nEND:VCALENDAR\n")
        self.fetch.answers = [text.encode()]
        self.configure(SECRET)
        fields = self.feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields["eventDays"], [1, 2, 3, 4, 5, 8, 15])
        walk = fields["events"][0]
        self.assertEqual((walk["title"], walk["start"]), ("Walk", london(2026, 12, 2, 13)))  # 08:00 New York

    def test_many_events_stay_within_the_limits(self) -> None:
        lines = ["BEGIN:VCALENDAR"]
        for index in range(40):
            lines += ["BEGIN:VEVENT", f"UID:{index}", f"DTSTART:202612{(index % 28) + 3:02d}T100000Z",
                      "SUMMARY:" + "Long title " * 20, "END:VEVENT"]
        lines.append("END:VCALENDAR")
        self.fetch.answers = ["\r\n".join(lines).encode()]
        self.configure(SECRET)
        fields = self.feed.collect()
        self.assert_valid(fields)
        self.assertEqual(len(fields["events"]), 6)
        self.assertLessEqual(max(len(event["title"].encode()) for event in fields["events"]), 64)


class ManagerTests(unittest.TestCase):
    def test_month_request_through_the_manager(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            clock = Clock(london(2026, 12, 2, 9, 0))
            feed = CalendarFeed(logger=lambda message: None, fetch=FetchRecorder(ics_bytes()), wall=clock.time,
                                clock=clock.monotonic)
            h = Harness([feed], Path(folder), validate=contract_validator())
            try:
                h.manager.start()
                h.manager.start_session({"calendar"})
                h.tick()
                self.assertEqual(h.of_type("info.calendar")[-1]["month"], 202612)
                self.assertEqual(h.manager.handle_action("info.calendar.month.202701"), ("performed", ""))
                h.tick()
                self.assertEqual(h.of_type("info.calendar")[-1]["month"], 202701)
                self.assertEqual(h.manager.handle_action("info.calendar.month.2027"), ("not_found", ""))
                saved = json.loads(h.path.read_text())
                self.assertEqual(saved["calendar"], {"enabled": True, "ics_urls": [], "interval_seconds": 900})
            finally:
                h.manager.shutdown()


if __name__ == "__main__":
    unittest.main()
