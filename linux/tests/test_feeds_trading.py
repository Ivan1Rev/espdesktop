"""Trading feed: symbol mapping, watchlist files, formatting, candles and requests.

The chart answers in fixtures/yahoo_chart_*.json are in the exact shape of Yahoo
Finance's v8 chart answer, built with fixed numbers (a live recording on
2026-12-06 was refused with HTTP 429). The fixtures/binance_klines_*.json are real
answers of Binance's public klines endpoint, recorded on 2026-12-06 (the 1m and the
two daily candles of PAXGUSDT for owner's note 19 the same evening). Nothing here
touches the network."""
from __future__ import annotations

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from feeds_support import Harness, contract_validator  # noqa: E402

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds import FeedError  # noqa: E402
from espdesktop_companion.feeds.trading import (  # noqa: E402
    TradingFeed,
    bare_symbol,
    binance_day_close,
    binance_day_url,
    binance_symbol,
    binance_url,
    build_binance,
    build_trading,
    format_change,
    format_percent,
    format_price,
    merge_bars,
    parse_watchlist,
    request_url,
    yahoo_symbol,
)
from espdesktop_companion.protocol import Protocol  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"
ANSWERS = {
    "GC=F": "yahoo_chart_gold_1h.json",
    "SPY": "yahoo_chart_spy_15m.json",
    "EURUSD=X": "yahoo_chart_eurusd_1d.json",
    "BTC-USD": "yahoo_chart_btc_1h.json",
}
BINANCE_ANSWERS = {
    ("BTCUSDT", "1h"): "binance_klines_btcusdt_1h.json",
    ("PAXGUSDT", "15m"): "binance_klines_paxgusdt_15m.json",
    ("EURUSDT", "1d"): "binance_klines_eurusdt_1d.json",
    ("PAXGUSDT", "1m"): "binance_klines_paxgusdt_1m.json",
    ("PAXGUSDT", "1d"): "binance_klines_paxgusdt_1d.json",
}
YAHOO_HOST = "query1.finance.yahoo.com"
BINANCE_HOST = "data-api.binance.vision"
LIMITED = FeedError(f"{YAHOO_HOST} answered HTTP 429")
UPDATED = 1796207580
SYMBOLS = ["XAUUSD", "SPY", "QQQ", "DIA", "BTCUSD", "EURUSD"]


def answer(name: str) -> dict:
    return json.loads((FIXTURES / name).read_text(encoding="utf-8"))


def frame_bytes(message_type: str, fields: dict) -> int:
    message = {"protocol": 4, "type": message_type, "generation": 4294967295, **fields}
    return len(json.dumps(message, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))


class FakeClock:
    def __init__(self) -> None:
        self.now = 1000.0
        self.slept: list[float] = []

    def monotonic(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.slept.append(seconds)
        self.now += seconds


class Recorder:
    """A fetch that answers from the fixtures and remembers the URLs."""

    def __init__(self, override: object = None, binance: object = None) -> None:
        self.urls: list[str] = []
        self.override = override  # Yahoo's answer (or error) instead of the fixture
        self.binance = binance  # Binance's answer (or error) instead of the fixture

    def __call__(self, url: str) -> object:
        self.urls.append(url)
        parts = urlsplit(url)
        if parts.hostname == BINANCE_HOST:
            if isinstance(self.binance, BaseException):
                raise self.binance
            if self.binance is not None:
                return self.binance
            query = parse_qs(parts.query)
            return answer(BINANCE_ANSWERS[(query["symbol"][0], query["interval"][0])])
        if isinstance(self.override, BaseException):
            raise self.override
        if self.override is not None:
            return self.override
        symbol = unquote(parts.path.rsplit("/", 1)[1])
        return answer(ANSWERS[symbol])

    def hosts(self) -> list[str]:
        return [urlsplit(url).hostname or "" for url in self.urls]


class SymbolTests(unittest.TestCase):
    def test_bare_symbols(self) -> None:
        self.assertEqual(bare_symbol("OANDA:XAUUSD"), "XAUUSD")
        self.assertEqual(bare_symbol(" amex:spy "), "SPY")
        self.assertEqual(bare_symbol("BRK.B"), "BRK.B")
        for bad in ("", "  ", None, 5, "NO SPACES", "a/b", "X" * 30):
            self.assertEqual(bare_symbol(bad), "")

    def test_yahoo_symbols(self) -> None:
        cases = {
            "XAUUSD": ("GC=F", "Gold (futures)"),
            "OANDA:XAUUSD": ("GC=F", "Gold (futures)"),
            "XAGUSD": ("SI=F", "Silver (futures)"),
            "EURUSD": ("EURUSD=X", ""),
            "FX:GBPJPY": ("GBPJPY=X", ""),
            "BTCUSD": ("BTC-USD", ""),
            "BINANCE:ETHUSDT": ("ETH-USD", ""),
            "SOLEUR": ("SOL-EUR", ""),
            "SPY": ("SPY", ""),
            "NASDAQ:AAPL": ("AAPL", ""),
            "BRK.B": ("BRK-B", ""),
            "USDOLLAR": ("USDOLLAR", ""),
        }
        for symbol, expected in cases.items():
            with self.subTest(symbol):
                self.assertEqual(yahoo_symbol(symbol), expected)

    def test_overrides_win(self) -> None:
        self.assertEqual(yahoo_symbol("US500", {"US500": "^GSPC"}), ("^GSPC", ""))
        self.assertEqual(yahoo_symbol("CAPITALCOM:US500", {"CAPITALCOM:US500": "ES=F"}), ("ES=F", ""))
        self.assertEqual(yahoo_symbol("XAUUSD", {"XAUUSD": "bad/value"}), ("GC=F", "Gold (futures)"))

    def test_request_url(self) -> None:
        url = request_url("GC=F", "4H")
        parts = urlsplit(url)
        self.assertEqual((parts.scheme, parts.hostname, parts.path),
                         ("https", "query1.finance.yahoo.com", "/v8/finance/chart/GC=F"))
        self.assertEqual(parse_qs(parts.query), {"interval": ["60m"], "range": ["3mo"]})
        self.assertIn("%5EGSPC", request_url("^GSPC", "1D"))

    def test_watchlist_export(self) -> None:
        text = "###Metals,OANDA:XAUUSD,TVC:SILVER,###Stocks,AMEX:SPY,NASDAQ:AAPL,AMEX:SPY,\n,BINANCE:BTCUSDT"
        self.assertEqual(parse_watchlist(text), ["XAUUSD", "SILVER", "SPY", "AAPL", "BTCUSDT"])


class FormatTests(unittest.TestCase):
    def test_prices(self) -> None:
        self.assertEqual(format_price(4218.6, 2), "4,218.60")
        self.assertEqual(format_price(97264.0795, 2), "97,264.08")
        self.assertEqual(format_price(1.16123, 4), "1.1612")
        self.assertEqual(format_change(31.4, 2), "+31.40")
        self.assertEqual(format_change(-0.00412, 4), "-0.0041")
        self.assertEqual(format_change(0.0000001, 4), "0.0000")
        self.assertEqual(format_change(-1234.5, 2), "-1,234.50")
        self.assertEqual(format_percent(0.7451), "+0.75%")
        self.assertEqual(format_percent(-12.3), "-12.30%")
        self.assertEqual(format_percent(0.001), "0.00%")


class BuildTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.trading", {"generation": 1, **fields}), fields)
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.trading", fields), [])
        self.assertLess(frame_bytes("info.trading", fields), 6490)  # the contract's ceiling without control chars

    def build(self, name: str, timeframe: str, selected: int = 0, label: str = "") -> dict:
        return build_trading(answer(name), symbols=SYMBOLS, selected=selected, timeframe=timeframe, name=label,
                             updated=UPDATED)

    def test_gold_hourly(self) -> None:
        fields = self.build("yahoo_chart_gold_1h.json", "1H", 0, "Gold (futures)")
        self.assert_valid(fields)
        self.assertEqual(fields["symbols"][0], {"id": "XAUUSD", "label": "XAUUSD"})
        self.assertEqual((fields["selected"], fields["timeframe"], fields["timeframeName"]), (0, 2, "1 hour"))
        self.assertEqual(fields["timeframes"], ["1m", "15m", "1H", "4H", "1D", "1W"])
        self.assertEqual(fields["name"], "Gold (futures)")
        self.assertEqual(fields["price"], "4,112.46")
        self.assertEqual((fields["change"], fields["changePercent"], fields["up"]), ("+11.16", "+0.27%", True))
        self.assertEqual(len(fields["candles"]), 40)
        last = fields["candles"][-1]
        self.assertEqual(last["c"], 4112.4555)  # two decimals more than the price
        for candle in fields["candles"]:
            self.assertLessEqual(candle["l"], min(candle["o"], candle["c"]))
            self.assertGreaterEqual(candle["h"], max(candle["o"], candle["c"]))

    def test_gaps_are_skipped(self) -> None:
        from espdesktop_companion.feeds.trading import _bars
        result = answer("yahoo_chart_gold_1h.json")["chart"]["result"][0]
        self.assertIsNone(result["indicators"]["quote"][0]["close"][-30])  # the fixture has one empty bar
        bars = _bars(result)
        self.assertEqual(len(bars), len(result["timestamp"]) - 1)
        self.assertNotIn(result["timestamp"][-30], [bar[0] for bar in bars])
        fields = self.build("yahoo_chart_gold_1h.json", "1H")
        self.assertEqual(len(fields["candles"]), 40)

    def test_stock_fifteen_minutes_against_the_previous_day(self) -> None:
        fields = self.build("yahoo_chart_spy_15m.json", "15m", 1)
        self.assert_valid(fields)
        self.assertEqual((fields["name"], fields["price"], fields["change"], fields["changePercent"]),
                         ("SPDR S&P 500", "681.91", "+0.55", "+0.08%"))
        data = answer("yahoo_chart_spy_15m.json")["chart"]["result"][0]
        closes = data["indicators"]["quote"][0]["close"]
        self.assertAlmostEqual(681.914714 - closes[25], 0.55, places=2)  # 26 bars a day: [25] closed Dec 1

    def test_forex_daily(self) -> None:
        fields = self.build("yahoo_chart_eurusd_1d.json", "1D", 5)
        self.assert_valid(fields)
        self.assertEqual((fields["price"], fields["change"], fields["changePercent"], fields["up"]),
                         ("1.1254", "-0.0041", "-0.37%", False))
        self.assertEqual(fields["timeframeName"], "1 day")

    def test_four_hours_merge_hourly_bars(self) -> None:
        fields = self.build("yahoo_chart_btc_1h.json", "4H", 4)
        self.assert_valid(fields)
        self.assertEqual((fields["timeframe"], fields["timeframeName"]), (3, "4 hours"))
        result = answer("yahoo_chart_btc_1h.json")["chart"]["result"][0]
        quote = result["indicators"]["quote"][0]
        # The last bucket of the last day (2026-12-02 12:00 and 13:00 UTC) is two hourly bars.
        self.assertEqual(fields["candles"][-1]["o"], round(quote["open"][-2], 4))
        self.assertEqual(fields["candles"][-1]["c"], round(quote["close"][-1], 4))
        self.assertEqual(fields["candles"][-1]["h"], round(max(quote["high"][-2:]), 4))

    def test_merge_restarts_every_local_day(self) -> None:
        hour = 3600
        bars = [(day * 86400 + h * hour, 1.0, 2.0, 0.5, 1.5) for day in (0, 1) for h in (9, 10, 11, 12, 13, 14, 15)]
        merged = merge_bars(bars, 4, 0)
        self.assertEqual([bar[0] % 86400 // hour for bar in merged], [9, 13, 9, 13])
        # Exchange-local days: at UTC-5 the bars of 03:00..06:00 UTC belong to the previous evening.
        late = [(h * hour, 1.0, 1.0, 1.0, 1.0) for h in (3, 4, 5, 6)]
        self.assertEqual(len(merge_bars(late, 4, -5 * hour)), 2)

    def test_weekly_change_is_against_the_previous_bar(self) -> None:
        data = answer("yahoo_chart_eurusd_1d.json")
        fields = build_trading(data, symbols=SYMBOLS, selected=5, timeframe="1W", name="", updated=UPDATED)
        self.assert_valid(fields)
        self.assertEqual((fields["timeframe"], fields["timeframeName"]), (5, "1 week"))

    def test_previous_close_from_yahoo_wins(self) -> None:
        data = answer("yahoo_chart_spy_15m.json")
        data["chart"]["result"][0]["meta"]["previousClose"] = 600.0
        fields = build_trading(data, symbols=SYMBOLS, selected=1, timeframe="15m", name="", updated=UPDATED)
        self.assertEqual(fields["change"], "+81.91")

    def test_errors(self) -> None:
        with self.assertRaisesRegex(FeedError, "No data found"):
            self.build("yahoo_chart_not_found.json", "1D")
        for bad in (None, [], {"chart": 5}, {"chart": {"result": [{}]}}):
            with self.subTest(bad=bad), self.assertRaises(FeedError):
                build_trading(bad, symbols=SYMBOLS, selected=0, timeframe="1D", name="", updated=UPDATED)

    def test_largest_message_stays_small(self) -> None:
        symbols = [f"SYMBOL{index:02d}ABCDEF" for index in range(12)]
        fields = build_trading(answer("yahoo_chart_btc_1h.json"), symbols=symbols, selected=11, timeframe="1H",
                               name="N" * 80, updated=UPDATED)
        self.assert_valid(fields)
        self.assertEqual(len(fields["symbols"]), 12)
        self.assertEqual(fields["symbols"][0]["label"], "SYMBOL00ABCD")  # cut to 12 bytes


class FeedTests(unittest.TestCase):
    def setUp(self) -> None:
        self.folder = tempfile.TemporaryDirectory()
        self.clock = FakeClock()
        self.fetch = Recorder()
        self.logs: list[str] = []
        self.feed = TradingFeed(logger=self.logs.append, fetch=self.fetch, wall=lambda: UPDATED,
                                clock=self.clock.monotonic, sleep=self.clock.sleep)

    def tearDown(self) -> None:
        self.folder.cleanup()

    def test_defaults(self) -> None:
        fields = self.feed.collect()
        self.assertEqual([item["id"] for item in fields["symbols"]], SYMBOLS)
        self.assertEqual((fields["selected"], fields["timeframe"], fields["name"]), (0, 2, "Gold (futures)"))
        self.assertIn("/chart/GC=F?interval=60m&range=1mo", self.fetch.urls[0])

    def test_never_two_requests_within_five_seconds(self) -> None:
        self.feed.collect()
        self.clock.now += 2
        self.feed.collect()
        self.assertEqual(self.clock.slept, [3.0])
        self.clock.now += 10
        self.feed.collect()
        self.assertEqual(self.clock.slept, [3.0])

    def test_symbol_and_timeframe_requests(self) -> None:
        self.feed.collect()
        self.assertEqual(self.feed.handle_action("symbol", ("1",), False), "performed")
        self.assertEqual(self.feed.handle_action("tf", ("1",), False), "performed")
        fields = self.feed.collect()
        self.assertEqual((fields["selected"], fields["timeframe"], fields["name"]), (1, 1, "SPDR S&P 500"))
        self.assertEqual(self.feed.settings["selected_symbol"], "SPY")
        self.assertEqual(self.feed.settings["timeframe"], "15m")
        for verb, args in (("symbol", ("6",)), ("symbol", ()), ("symbol", ("a",)), ("tf", ("6",)), ("tf", ("1", "2"))):
            with self.subTest(verb=verb, args=args):
                self.assertEqual(self.feed.handle_action(verb, args, False), "not_found")
        self.assertIsNone(self.feed.handle_action("zoom", (), False))

    def test_one_minute_pace(self) -> None:
        # Owner's note 19: the open 1m chart (it asks every 20 s) is fetched every 20 s.
        self.feed.handle_action("tf", ("0",), False)
        self.assertEqual(self.feed.timeframe, "1m")
        self.assertEqual(self.feed.next_interval(), 20.0)
        self.clock.now += 59
        self.assertEqual(self.feed.next_interval(), 20.0)
        self.clock.now += 2  # no request for a minute: the sheet closed
        self.assertEqual(self.feed.next_interval(), 60.0)
        self.clock.now += 600
        self.assertEqual(self.feed.next_interval(), 900.0)
        self.feed.requested()
        self.assertEqual(self.feed.next_interval(), 20.0)
        self.feed.handle_action("tf", ("1",), False)  # 15m keeps the minute pace
        self.assertEqual(self.feed.next_interval(), 60.0)
        for value, expected in ((5, 15.0), (45, 45.0), (10**6, 60.0), ("x", 20.0)):
            with self.subTest(value=value):
                self.feed.configure({**TradingFeed.DEFAULTS, "timeframe": "1m", "minute_interval_seconds": value})
                self.feed.requested()
                self.assertEqual(self.feed.next_interval(), expected)  # never slower than active_interval

    def test_one_minute_from_yahoo(self) -> None:
        self.feed.configure({**TradingFeed.DEFAULTS, "timeframe": "1m"})
        fields = self.feed.collect()
        self.assertIn("/chart/GC=F?interval=1m&range=2d", self.fetch.urls[0])
        self.assertEqual((fields["timeframe"], fields["timeframeName"]), (0, "1 minute"))
        self.assertEqual(fields["timeframes"][0], "1m")

    def test_refresh_pace_follows_the_display(self) -> None:
        self.assertEqual(self.feed.next_interval(), 900.0)
        self.feed.requested()
        self.assertEqual(self.feed.next_interval(), 60.0)
        self.clock.now += 599
        self.assertEqual(self.feed.next_interval(), 60.0)
        self.clock.now += 2
        self.assertEqual(self.feed.next_interval(), 900.0)
        self.feed.handle_action("tf", ("3",), False)  # a choice on the display counts as asking
        self.assertEqual(self.feed.next_interval(), 60.0)

    def test_settings(self) -> None:
        self.feed.configure({**TradingFeed.DEFAULTS, "symbols": ["NASDAQ:AAPL", "aapl", "bad symbol", "EURUSD"],
                             "selected_symbol": "EURUSD", "timeframe": "nope", "yahoo_map": {"AAPL": "SPY"},
                             "active_interval_seconds": 1, "idle_interval_seconds": 10**9})
        self.assertEqual(self.feed.symbols, ["AAPL", "EURUSD"])
        self.assertEqual((self.feed.selected_symbol, self.feed.timeframe), ("EURUSD", "1H"))
        self.assertEqual((self.feed.active_interval, self.feed.idle_interval), (15.0, 86400.0))
        self.feed.selected_symbol = "AAPL"
        self.feed.timeframe = "1D"
        self.assertEqual(self.feed.collect()["name"], "SPDR S&P 500")  # through the override

    def test_a_selected_symbol_no_longer_listed_falls_back_to_the_first(self) -> None:
        self.feed.configure({**TradingFeed.DEFAULTS, "selected_symbol": "TSLA"})
        self.assertEqual(self.feed.collect()["selected"], 0)

    def test_no_symbols(self) -> None:
        self.feed.configure({**TradingFeed.DEFAULTS, "symbols": []})
        fields = self.feed.collect()
        self.assertEqual((fields["symbols"], fields["candles"], fields["price"]), ([], [], ""))
        self.assertEqual(self.fetch.urls, [])
        self.assertTrue(feeds.contract_accepts(Protocol.load(), "info.trading", {"generation": 1, **fields}))

    def test_watchlist_file(self) -> None:
        path = Path(self.folder.name) / "watchlist.txt"
        path.write_text("###Main,AMEX:SPY,OANDA:XAUUSD,###Crypto,BITSTAMP:BTCUSD", encoding="utf-8")
        self.feed.configure({**TradingFeed.DEFAULTS, "watchlist_file": str(path), "selected_symbol": "XAUUSD"})
        fields = self.feed.collect()
        self.assertEqual([item["id"] for item in fields["symbols"]], ["SPY", "XAUUSD", "BTCUSD"])
        self.assertEqual(fields["selected"], 1)
        self.assertEqual(self.feed.handle_action("symbol", ("2",), False), "performed")
        self.assertEqual(self.feed.settings["selected_symbol"], "BTCUSD")
        path.write_text("AMEX:SPY,FX:EURUSD", encoding="utf-8")
        os.utime(path, ns=(10**18, 10**18))
        self.clock.now += 10
        fields = self.feed.collect()
        self.assertEqual([item["id"] for item in fields["symbols"]], ["SPY", "EURUSD"])
        self.assertEqual(fields["selected"], 0)  # BTCUSD left the list

    def test_missing_watchlist_file_falls_back_once(self) -> None:
        self.feed.configure({**TradingFeed.DEFAULTS, "watchlist_file": str(Path(self.folder.name) / "none.txt")})
        self.feed.collect()
        self.clock.now += 10
        self.feed.collect()
        self.assertEqual(len([line for line in self.logs if "watchlist" in line]), 1)

    def test_fetch_errors_reach_the_manager(self) -> None:
        feed = TradingFeed(logger=self.logs.append, fetch=Recorder(FeedError("query1.finance.yahoo.com answered HTTP 429")),
                           wall=lambda: UPDATED, clock=self.clock.monotonic, sleep=self.clock.sleep)
        feed.configure({**TradingFeed.DEFAULTS, "fallback_source": "none"})
        with self.assertRaisesRegex(FeedError, "429"):
            feed.collect()


class BinanceBuildTests(unittest.TestCase):
    """The fallback's answer becomes exactly the message Yahoo's would."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.trading", {"generation": 1, **fields}), fields)
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.trading", fields), [])
        self.assertLess(frame_bytes("info.trading", fields), 6490)

    def build(self, name: str, timeframe: str, selected: int, label: str) -> dict:
        return build_binance(answer(name), symbols=SYMBOLS, selected=selected, timeframe=timeframe, name=label,
                             updated=UPDATED)

    def test_pairs(self) -> None:
        cases = {
            "XAUUSD": ("PAXGUSDT", "Gold (PAXG token)"),
            "OANDA:XAUUSD": ("PAXGUSDT", "Gold (PAXG token)"),
            "EURUSD": ("EURUSDT", "Euro (EUR/USDT)"),
            "BTCUSD": ("BTCUSDT", "BTC/USDT"),
            "BINANCE:ETHUSDT": ("ETHUSDT", "ETH/USDT"),
        }
        for symbol, expected in cases.items():
            with self.subTest(symbol):
                self.assertEqual(binance_symbol(symbol), expected)
        for symbol in ("SPY", "QQQ", "DIA", "NASDAQ:AAPL", "GBPUSD", "SOLEUR", "XAGUSD"):
            with self.subTest(symbol):
                self.assertIsNone(binance_symbol(symbol))

    def test_overrides(self) -> None:
        self.assertEqual(binance_symbol("SPY", {"SPY": "spyx"}), ("SPYX", "SPYX"))
        self.assertEqual(binance_symbol("XAUUSD", {"XAUUSD": {"pair": "PAXGUSDT", "name": "Gold token"}}),
                         ("PAXGUSDT", "Gold token"))
        self.assertIsNone(binance_symbol("BTCUSD", {"BTCUSD": ""}))  # no fallback for this one
        self.assertIsNone(binance_symbol("BTCUSD", {"BTCUSD": None}))
        self.assertEqual(binance_symbol("BTCUSD", {"BTCUSD": "bad/pair"}), ("BTCUSDT", "BTC/USDT"))

    def test_url(self) -> None:
        for timeframe, interval, limit in (("15m", "15m", "100"), ("1H", "1h", "40"), ("4H", "4h", "40"),
                                           ("1D", "1d", "40"), ("1W", "1w", "40")):
            parts = urlsplit(binance_url("BTCUSDT", timeframe))
            self.assertEqual((parts.scheme, parts.hostname, parts.path),
                             ("https", BINANCE_HOST, "/api/v3/klines"))
            self.assertEqual(parse_qs(parts.query),
                             {"symbol": ["BTCUSDT"], "interval": [interval], "limit": [limit]})

    def test_one_minute_urls(self) -> None:
        parts = urlsplit(binance_url("PAXGUSDT", "1m"))
        self.assertEqual(parse_qs(parts.query), {"symbol": ["PAXGUSDT"], "interval": ["1m"], "limit": ["40"]})
        parts = urlsplit(binance_day_url("PAXGUSDT"))
        self.assertEqual((parts.hostname, parts.path), (BINANCE_HOST, "/api/v3/klines"))
        self.assertEqual(parse_qs(parts.query), {"symbol": ["PAXGUSDT"], "interval": ["1d"], "limit": ["2"]})

    def test_day_close(self) -> None:
        rows = answer("binance_klines_paxgusdt_1d.json")
        today = rows[-1][0] // 86_400_000
        self.assertEqual(binance_day_close(rows, today), float(rows[-2][4]))
        self.assertEqual(binance_day_close(rows, today + 1), float(rows[-1][4]))  # today's row is yesterday's now
        for bad in (None, {}, [], [["x"]], rows[-1:]):
            with self.subTest(bad=bad):
                self.assertIsNone(binance_day_close(bad, today))

    def test_gold_token_one_minute_against_the_previous_utc_day(self) -> None:
        rows = answer("binance_klines_paxgusdt_1m.json")
        days = answer("binance_klines_paxgusdt_1d.json")
        base = float(days[-2][4])
        fields = build_binance(rows, symbols=SYMBOLS, selected=0, timeframe="1m", name="Gold (PAXG token)",
                               updated=UPDATED, day_close=base)
        self.assert_valid(fields)
        price = float(rows[-1][4])
        self.assertEqual((fields["timeframe"], fields["timeframeName"]), (0, "1 minute"))
        self.assertEqual(len(fields["candles"]), 40)
        self.assertEqual(fields["change"], f"{price - base:+,.2f}")
        # Without the day's close (it could not be fetched) the change stays empty.
        fields = build_binance(rows, symbols=SYMBOLS, selected=0, timeframe="1m", name="x", updated=UPDATED)
        self.assertEqual((fields["change"], fields["changePercent"]), ("", ""))

    def test_gold_token_fifteen_minutes_against_the_previous_utc_day(self) -> None:
        fields = self.build("binance_klines_paxgusdt_15m.json", "15m", 0, "Gold (PAXG token)")
        self.assert_valid(fields)
        rows = answer("binance_klines_paxgusdt_15m.json")
        last_day = rows[-1][0] // 86_400_000
        previous = [row for row in rows if row[0] // 86_400_000 < last_day][-1]
        price = float(rows[-1][4])
        self.assertEqual(fields["name"], "Gold (PAXG token)")
        self.assertEqual(fields["price"], f"{price:,.2f}")
        self.assertEqual(fields["change"], f"{price - float(previous[4]):+,.2f}")
        self.assertEqual(len(fields["candles"]), 40)  # 100 asked for, the last 40 shown
        self.assertEqual(fields["candles"][-1]["c"], round(price, 4))
        for candle in fields["candles"]:
            self.assertLessEqual(candle["l"], min(candle["o"], candle["c"]))
            self.assertGreaterEqual(candle["h"], max(candle["o"], candle["c"]))

    def test_bitcoin_hourly_and_four_hours(self) -> None:
        for timeframe, index in (("1H", 2), ("4H", 3)):
            with self.subTest(timeframe):
                fields = self.build("binance_klines_btcusdt_1h.json", timeframe, 4, "BTC/USDT")
                self.assert_valid(fields)
                self.assertEqual((fields["selected"], fields["timeframe"], fields["name"]), (4, index, "BTC/USDT"))
                self.assertEqual(len(fields["candles"]), 40)

    def test_euro_daily_and_weekly_against_the_previous_candle(self) -> None:
        rows = answer("binance_klines_eurusdt_1d.json")
        expected = float(rows[-1][4]) - float(rows[-2][4])
        for timeframe in ("1D", "1W"):
            with self.subTest(timeframe):
                fields = self.build("binance_klines_eurusdt_1d.json", timeframe, 5, "Euro (EUR/USDT)")
                self.assert_valid(fields)
                self.assertEqual(fields["price"], f"{float(rows[-1][4]):,.4f}")  # four decimals below 100
                self.assertEqual(fields["change"], f"{expected:+,.4f}")
                self.assertEqual(fields["up"], expected >= 0)

    def test_same_fields_as_yahoo(self) -> None:
        yahoo = build_trading(answer("yahoo_chart_btc_1h.json"), symbols=SYMBOLS, selected=4, timeframe="1H",
                              name="x", updated=UPDATED)
        binance = self.build("binance_klines_btcusdt_1h.json", "1H", 4, "x")
        self.assertEqual(list(yahoo), list(binance))
        self.assertEqual({key: type(value) for key, value in yahoo.items()},
                         {key: type(value) for key, value in binance.items()})

    def test_errors(self) -> None:
        for bad in (None, {}, {"code": -1121, "msg": "Invalid symbol."}, [], [["x"]], [[1, "a", "b", "c", "d"]]):
            with self.subTest(bad=bad), self.assertRaises(FeedError):
                build_binance(bad, symbols=SYMBOLS, selected=0, timeframe="1H", name="", updated=UPDATED)


class FallbackTests(unittest.TestCase):
    def setUp(self) -> None:
        self.clock = FakeClock()
        self.logs: list[str] = []

    def feed(self, fetch: Recorder, **settings: object) -> TradingFeed:
        feed = TradingFeed(logger=self.logs.append, fetch=fetch, wall=lambda: UPDATED,
                           clock=self.clock.monotonic, sleep=self.clock.sleep)
        feed.configure({**TradingFeed.DEFAULTS, **settings})
        return feed

    def test_yahoo_limited_uses_binance_then_rests_yahoo(self) -> None:
        fetch = Recorder(LIMITED)
        feed = self.feed(fetch, timeframe="15m")
        fields = feed.collect()
        self.assertEqual(fetch.hosts(), [YAHOO_HOST, BINANCE_HOST])
        self.assertEqual(self.clock.slept, [])  # the five-second gap is per host
        self.assertEqual((fields["selected"], fields["name"], fields["price"]), (0, "Gold (PAXG token)", "3,759.58"))
        self.assertTrue(feeds.contract_accepts(Protocol.load(), "info.trading", {"generation": 1, **fields}))
        self.assertEqual(len([line for line in self.logs if "paused for 30 min" in line]), 1)
        # Within the pause Yahoo is not asked at all.
        self.clock.now += 60
        feed.collect()
        self.clock.now += 1600
        feed.collect()
        self.assertEqual(fetch.hosts(), [YAHOO_HOST, BINANCE_HOST, BINANCE_HOST, BINANCE_HOST])
        # After it, Yahoo is tried first again; the same failure is not logged twice.
        self.clock.now += 200
        feed.collect()
        self.assertEqual(fetch.hosts()[-2:], [YAHOO_HOST, BINANCE_HOST])
        self.assertEqual(len([line for line in self.logs if "paused" in line]), 1)
        fetch.override = None
        self.clock.now += 1801
        fields = feed.collect()
        self.assertEqual(fetch.hosts()[-1], YAHOO_HOST)
        self.assertEqual(fields["name"], "Gold (futures)")
        self.assertIn("Info feed trading: Yahoo Finance answers again", self.logs)

    def test_one_minute_fallback_asks_the_day_close_once_a_day(self) -> None:
        rows = answer("binance_klines_paxgusdt_1m.json")
        wall = [rows[-1][0] / 1000 + 30]
        fetch = Recorder(LIMITED)
        feed = TradingFeed(logger=self.logs.append, fetch=fetch, wall=lambda: wall[0],
                           clock=self.clock.monotonic, sleep=self.clock.sleep)
        feed.configure({**TradingFeed.DEFAULTS, "timeframe": "1m"})
        fields = feed.collect()
        self.assertEqual(fetch.hosts(), [YAHOO_HOST, BINANCE_HOST, BINANCE_HOST])
        self.assertIn("interval=1m", fetch.urls[1])
        self.assertIn("interval=1d", fetch.urls[2])
        self.assertTrue(fields["change"])
        self.assertTrue(feeds.contract_accepts(Protocol.load(), "info.trading", {"generation": 1, **fields}))
        self.clock.now += 20
        wall[0] += 20
        feed.collect()
        self.assertEqual(fetch.hosts()[3:], [BINANCE_HOST])  # the day's close is known
        # A failed day request is retried after five minutes, not on every refresh.
        wall[0] += 86400
        fetch.binance = FeedError("no")
        with self.assertRaises(FeedError):
            feed.collect()
        fetch.binance = None
        feed._day_closes.clear()
        feed._day_closes["PAXGUSDT"] = (int(wall[0] // 86400), None, wall[0] + 300)
        feed.collect()
        self.assertNotIn("interval=1d", fetch.urls[-1])
        wall[0] += 301
        feed.collect()
        self.assertIn("interval=1d", fetch.urls[-1])

    def test_other_failures_pause_yahoo_briefly(self) -> None:
        fetch = Recorder(FeedError(f"could not reach {YAHOO_HOST} (timed out)"))
        feed = self.feed(fetch, selected_symbol="BTCUSD")
        self.assertEqual(feed.collect()["name"], "BTC/USDT")
        self.clock.now += 299
        feed.collect()
        self.clock.now += 2
        feed.collect()
        self.assertEqual(fetch.hosts(), [YAHOO_HOST, BINANCE_HOST, BINANCE_HOST, YAHOO_HOST, BINANCE_HOST])

    def test_yahoo_answering_never_asks_binance(self) -> None:
        fetch = Recorder()
        feed = self.feed(fetch)
        for symbol in ("XAUUSD", "BTCUSD", "EURUSD", "SPY"):
            feed.selected_symbol = symbol
            self.clock.now += 10
            feed.collect()
        self.assertEqual(set(fetch.hosts()), {YAHOO_HOST})

    def test_symbol_without_a_pair_fails_as_before(self) -> None:
        fetch = Recorder(LIMITED)
        feed = self.feed(fetch, selected_symbol="SPY")
        with self.assertRaisesRegex(FeedError, "HTTP 429"):
            feed.collect()
        self.clock.now += 60
        with self.assertRaisesRegex(FeedError, "HTTP 429.*not asked again for 29 min"):
            feed.collect()
        self.assertEqual(fetch.hosts(), [YAHOO_HOST])  # no fallback, and Yahoo rests

    def test_fallback_switched_off(self) -> None:
        fetch = Recorder(LIMITED)
        feed = self.feed(fetch, fallback_source="none")
        with self.assertRaisesRegex(FeedError, "HTTP 429"):
            feed.collect()
        self.assertEqual(fetch.hosts(), [YAHOO_HOST])
        self.assertFalse([line for line in self.logs if "Binance" in line])
        for value, expected in (("Binance", "binance"), ("other", "binance"), (None, "binance"), ("NONE", "none")):
            feed.configure({**TradingFeed.DEFAULTS, "fallback_source": value})
            self.assertEqual(feed.fallback, expected)

    def test_binance_map_from_settings(self) -> None:
        fetch = Recorder(LIMITED)
        feed = self.feed(fetch, symbols=["SPY", "XAUUSD", "BTCUSD"], selected_symbol="SPY", timeframe="1H",
                         binance_map={"spy": {"pair": "btcusdt", "name": "Not really SPY"}, "XAUUSD": "", 5: "x",
                                      "BTCUSD": 7})
        self.assertEqual(feed.collect()["name"], "Not really SPY")
        self.assertIn("symbol=BTCUSDT", fetch.urls[-1])
        feed.selected_symbol = "XAUUSD"
        self.clock.now += 10
        with self.assertRaisesRegex(FeedError, "HTTP 429"):
            feed.collect()  # "" turns its fallback off
        feed.selected_symbol = "BTCUSD"
        self.clock.now += 10
        self.assertEqual(feed.collect()["name"], "BTC/USDT")  # a wrong-typed value is ignored

    def test_both_sources_failing(self) -> None:
        fetch = Recorder(LIMITED, binance=FeedError(f"{BINANCE_HOST} answered HTTP 451"))
        feed = self.feed(fetch)
        with self.assertRaisesRegex(FeedError, "HTTP 429.*PAXGUSDT failed too.*HTTP 451"):
            feed.collect()

    def test_settings_file_keeps_the_users_keys(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "feeds.json"
            old = {key: value for key, value in TradingFeed.DEFAULTS.items()
                   if key not in ("fallback_source", "binance_map")}
            user = {"version": 1, "trading": {**old, "symbols": ["SPY", "BTCUSD"], "yahoo_map": {"US500": "^GSPC"},
                                              "my_note": "kept"}}
            path.write_text(json.dumps(user), encoding="utf-8")
            config = feeds.FeedsConfig(path, logger=self.logs.append)
            config.register("trading", TradingFeed.DEFAULTS)
            config.load()
            self.assertEqual(json.loads(path.read_text(encoding="utf-8")), user)  # nothing rewritten
            section = config.section("trading")
            self.assertEqual((section["fallback_source"], section["binance_map"]), ("binance", {}))
            self.assertEqual((section["symbols"], section["my_note"]), (["SPY", "BTCUSD"], "kept"))
            self.assertTrue(config.set("trading", "binance_map", {"SOLUSD": "SOLUSDT"}))
            saved = json.loads(path.read_text(encoding="utf-8"))["trading"]
            self.assertEqual({key: saved[key] for key in user["trading"]}, user["trading"])
            self.assertEqual(saved["binance_map"], {"SOLUSD": "SOLUSDT"})


class ManagerTests(unittest.TestCase):
    """The manager hooks the trading feed uses: refresh noted, interval per run, choices saved."""

    def setUp(self) -> None:
        self.folder = tempfile.TemporaryDirectory()
        self.clock = FakeClock()
        self.feed = TradingFeed(logger=lambda message: None, fetch=Recorder(), wall=lambda: UPDATED,
                                clock=self.clock.monotonic, sleep=self.clock.sleep)
        self.feed.jitter = 0.0
        self.h = Harness([self.feed], Path(self.folder.name), validate=contract_validator())

    def tearDown(self) -> None:
        self.h.manager.shutdown()
        self.folder.cleanup()

    def test_pace_refresh_and_saved_choices(self) -> None:
        h = self.h
        h.manager.start()
        self.assertEqual(h.manager.start_session({"trading"}), ("trading",))
        h.tick()
        self.assertEqual(len(h.of_type("info.trading")), 1)
        schedule = h.entry("trading").schedule
        self.assertAlmostEqual(schedule.next_due - h.clock.now, 900.0)
        self.assertEqual(h.manager.handle_action("info.trading.refresh"), ("performed", ""))
        h.tick(5)
        self.assertAlmostEqual(schedule.next_due - h.clock.now, 60.0)  # the display is watching
        self.assertEqual(h.manager.handle_action("info.trading.symbol.4"), ("performed", ""))
        h.tick(6)
        sent = h.of_type("info.trading")[-1]
        self.assertEqual((sent["selected"], sent["name"]), (4, "Bitcoin USD"))
        saved = json.loads(h.path.read_text(encoding="utf-8"))
        self.assertEqual(saved["trading"]["selected_symbol"], "BTCUSD")
        self.assertEqual(h.entry("trading").settings["selected_symbol"], "BTCUSD")
        h.manager._check_config(force=True)
        self.assertEqual(h.log_lines("settings file changed"), [])
        self.assertEqual(h.manager.handle_action("info.trading.tf.9"), ("not_found", ""))

    def test_fallback_message_passes_the_contract_check(self) -> None:
        h = self.h
        self.feed._fetch = Recorder(LIMITED)
        h.manager.start()
        h.manager.start_session({"trading"})
        self.assertEqual(h.manager.handle_action("info.trading.tf.1"), ("performed", ""))  # 15m
        h.tick()
        sent = h.of_type("info.trading")
        self.assertEqual(len(sent), 1, h.logs)  # the manager's contract check let it through
        self.assertEqual((sent[0]["name"], len(sent[0]["candles"])), ("Gold (PAXG token)", 40))


if __name__ == "__main__":
    unittest.main()
