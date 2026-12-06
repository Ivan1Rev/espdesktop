"""Trading feed (``info.trading``): a small candle chart of one symbol from a watchlist.

Prices come from Yahoo Finance's chart endpoint
(``https://query1.finance.yahoo.com/v8/finance/chart/<symbol>``). It is free and
needs no key or account, but it is UNOFFICIAL: Yahoo may change it, limit it
(HTTP 429) or turn it off at any time. When it fails the display keeps the last
chart it got and the feed tries again later, less and less often. Only the
symbol, the interval and the range are sent, with a generic browser
User-Agent (Yahoo refuses requests without one); no account, no cookie.

When Yahoo fails (HTTP 429 or any other failed request) it is paused: not asked
again for 30 minutes after a 429, 5 minutes after anything else. Meanwhile, and
for the failed request itself, a symbol that has a pair on Binance's public
market-data API (``https://data-api.binance.vision/api/v3/klines``, no key, no
account) is charted from Binance instead: crypto ``XXXUSD``/``XXXUSDT`` ->
``XXXUSDT``, ``XAUUSD`` -> ``PAXGUSDT`` (a gold-backed token, named "Gold (PAXG
token)"), ``EURUSD`` -> ``EURUSDT`` (named "Euro (EUR/USDT)"). Symbols without a
pair (US stocks and ETFs such as SPY, QQQ, DIA) fail as before: no made-up data.
The message is the same whichever source answered; only ``name`` differs.

feeds.json section:

    "trading": {"enabled": true,
                "symbols": ["XAUUSD", "SPY", "QQQ", "DIA", "BTCUSD", "EURUSD"],
                "watchlist_file": "", "yahoo_map": {},
                "selected_symbol": "XAUUSD", "timeframe": "1H",
                "active_interval_seconds": 60, "idle_interval_seconds": 900,
                "minute_interval_seconds": 20,
                "fallback_source": "binance", "binance_map": {}}

``symbols``: TradingView-style symbols (``EXCHANGE:`` prefixes are allowed and
dropped), at most 12. ``watchlist_file``: a TradingView watchlist export (a
text file of comma-separated ``EXCHANGE:SYMBOL`` items, section headers start
with ``###``); when it is set and readable it replaces ``symbols`` and is read
again whenever it changes. ``yahoo_map``: your own symbol -> Yahoo symbol
overrides, e.g. ``{"US500": "^GSPC"}``. ``selected_symbol`` and ``timeframe``
remember the display's last choice. ``fallback_source``: ``"binance"`` (default)
or ``"none"`` (Yahoo only). ``binance_map``: your own symbol -> Binance pair
overrides, a pair (``{"SOLUSD": "SOLUSDT"}``), a pair and a name
(``{"XAUUSD": {"pair": "PAXGUSDT", "name": "Gold token"}}``) or ``""`` for no
fallback for that symbol.

The selected symbol is fetched every ``active_interval_seconds`` while the
display has asked for trading data in the last ten minutes (it asks when the
chart sheet opens), otherwise every ``idle_interval_seconds``; never more than
one request every five seconds to the same host. The 1-minute chart ("1m",
the first timeframe chip) is fetched every ``minute_interval_seconds`` (15..300,
default 20) while the display asked in the last minute (the open sheet asks
every 20 s), so the fast pace ends soon after the sheet closes. On 1m the change
is measured against the previous day's close as on the other intraday charts;
from Binance that close comes from one extra daily-candle request per symbol
and UTC day.
"""
from __future__ import annotations

import math
import os
import re
import threading
import time
from pathlib import Path
from typing import Callable
from urllib.parse import quote, urlencode

from .base import Feed, FeedError, Logger, index_argument, latin_text
from .fetch import get_json

API_URL = "https://query1.finance.yahoo.com/v8/finance/chart/"
# Yahoo answers requests without a browser-like User-Agent with an error. A
# generic one, the same for every user: nothing personal leaves the computer.
BROWSER_USER_AGENT = "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0"
REQUEST_TIMEOUT = 10.0
MAX_RESPONSE_BYTES = 1_048_576
MIN_REQUEST_GAP = 5.0  # never two requests to Yahoo closer than this
ACTIVE_WINDOW = 600.0  # the display asked for trading data this recently: refresh often
MAX_SYMBOLS = 12
CANDLES = 40
ID_BYTES = 24
LABEL_BYTES = 12
NAME_BYTES = 48
WATCHLIST_MAX_BYTES = 65536
PRICE_LIMIT = 1_000_000_000

DEFAULT_SYMBOLS = ["XAUUSD", "SPY", "QQQ", "DIA", "BTCUSD", "EURUSD"]

# Timeframe chip -> (Yahoo interval, Yahoo range, hourly candles merged into one, long name)
# 1m asks for two days so 40 candles and the previous day's close are there
# just after the day starts too.
TIMEFRAMES: dict[str, tuple[str, str, int, str]] = {
    "1m": ("1m", "2d", 1, "1 minute"),
    "15m": ("15m", "5d", 1, "15 minutes"),
    "1H": ("60m", "1mo", 1, "1 hour"),
    "4H": ("60m", "3mo", 4, "4 hours"),
    "1D": ("1d", "6mo", 1, "1 day"),
    "1W": ("1wk", "2y", 1, "1 week"),
}
TIMEFRAME_ORDER = ("1m", "15m", "1H", "4H", "1D", "1W")
MINUTE_TIMEFRAME = "1m"
MINUTE_WINDOW = 60.0  # the open 1m chart asks every 20 s; the fast pace needs a request this recent

# TradingView symbols Yahoo knows under another name. Futures stand in for spot
# metals and oils, so their name says so.
SYMBOL_TABLE: dict[str, tuple[str, str]] = {
    "XAUUSD": ("GC=F", "Gold (futures)"),
    "GOLD": ("GC=F", "Gold (futures)"),
    "XAGUSD": ("SI=F", "Silver (futures)"),
    "SILVER": ("SI=F", "Silver (futures)"),
    "XPTUSD": ("PL=F", "Platinum (futures)"),
    "XPDUSD": ("PA=F", "Palladium (futures)"),
    "USOIL": ("CL=F", "Crude oil WTI (futures)"),
    "UKOIL": ("BZ=F", "Brent oil (futures)"),
    "SPX": ("^GSPC", "S&P 500 index"),
    "NDX": ("^NDX", "Nasdaq 100 index"),
    "DJI": ("^DJI", "Dow Jones index"),
    "VIX": ("^VIX", "Volatility index"),
}
CURRENCIES = frozenset(
    "USD EUR GBP JPY CHF CAD AUD NZD CNY CNH HKD SGD SEK NOK DKK PLN CZK HUF TRY ZAR MXN BRL INR KRW "
    "AED SAR ILS THB IDR MYR PHP RUB".split()
)
CRYPTO = frozenset(
    "BTC ETH SOL XRP DOGE ADA LTC BNB DOT AVAX LINK TRX MATIC POL SHIB XLM BCH ATOM UNI ETC TON".split()
)
_CRYPTO_QUOTES = ("USDT", "USDC", "USD", "EUR", "GBP")
_PLAIN = re.compile(r"[A-Z0-9][A-Z0-9.\-=^]{0,23}")
_YAHOO = re.compile(r"[A-Za-z0-9.\-=^]{1,24}")

Fetch = Callable[[str], object]


# -- symbols -------------------------------------------------------------------------


def bare_symbol(text: object) -> str:
    """``OANDA:XAUUSD`` -> ``XAUUSD``; '' for anything unusable."""
    if not isinstance(text, str):
        return ""
    value = text.strip().upper()
    if ":" in value:
        value = value.rsplit(":", 1)[1]
    value = value.strip()
    return value if _PLAIN.fullmatch(value) else ""


def yahoo_symbol(symbol: str, overrides: dict | None = None) -> tuple[str, str]:
    """(Yahoo symbol, fixed display name or '') for a TradingView-style symbol."""
    bare = bare_symbol(symbol)
    for key in (symbol.strip().upper() if isinstance(symbol, str) else "", bare):
        mapped = (overrides or {}).get(key)
        if isinstance(mapped, str) and _YAHOO.fullmatch(mapped.strip()):
            return mapped.strip(), ""
    if bare in SYMBOL_TABLE:
        return SYMBOL_TABLE[bare]
    for quote_currency in _CRYPTO_QUOTES:
        base = bare[: -len(quote_currency)]
        if bare.endswith(quote_currency) and base in CRYPTO:
            return f"{base}-{'USD' if quote_currency.startswith('USD') else quote_currency}", ""
    if len(bare) == 6 and bare[:3] in CURRENCIES and bare[3:] in CURRENCIES:
        return f"{bare}=X", ""
    if re.fullmatch(r"[A-Z]+\.[A-Z]", bare):  # BRK.B -> BRK-B
        return bare.replace(".", "-"), ""
    return bare, ""


def parse_watchlist(text: str) -> list[str]:
    """Symbols of a TradingView watchlist export, in order, without duplicates or ``###`` sections."""
    symbols: list[str] = []
    for item in re.split(r"[,\n\r]+", text):
        item = item.strip()
        if not item or item.startswith("###"):
            continue
        bare = bare_symbol(item)
        if bare and bare not in symbols:
            symbols.append(bare)
    return symbols


def clean_symbols(values: object) -> list[str]:
    if not isinstance(values, list):
        return []
    symbols: list[str] = []
    for value in values:
        bare = bare_symbol(value)
        if bare and bare not in symbols:
            symbols.append(bare)
    return symbols[:MAX_SYMBOLS]


# -- numbers -------------------------------------------------------------------------


def decimals_for(price: float) -> int:
    """Decimals a price is shown with: 2 from 100 up, 4 from 1, 6 below."""
    size = abs(price)
    if size >= 100:
        return 2
    if size >= 1:
        return 4
    return 6


def format_price(value: float, decimals: int) -> str:
    return f"{value:,.{decimals}f}"


def format_change(value: float, decimals: int) -> str:
    text = f"{abs(value):,.{decimals}f}"
    if float(text.replace(",", "")) == 0:
        return "0." + "0" * decimals if decimals else "0"
    return ("+" if value > 0 else "-") + text


def format_percent(value: float) -> str:
    text = f"{abs(value):.2f}"
    if float(text) == 0:
        return "0.00%"
    return ("+" if value > 0 else "-") + text + "%"


def _price(value: object) -> float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    if not math.isfinite(number) or abs(number) >= PRICE_LIMIT:
        return None
    return number


def _round_price(value: float, decimals: int) -> float:
    """Candle prices with two decimals more than the price is shown with (at most six)."""
    return round(value, min(6, decimals + 2))


# -- the chart answer ----------------------------------------------------------------


def _bars(result: dict) -> list[tuple[int, float, float, float, float]]:
    """(time, open, high, low, close) of every complete bar, oldest first."""
    times = result.get("timestamp")
    indicators = result.get("indicators")
    quotes = indicators.get("quote") if isinstance(indicators, dict) else None
    quote_block = quotes[0] if isinstance(quotes, list) and quotes and isinstance(quotes[0], dict) else None
    if not isinstance(times, list) or quote_block is None:
        return []
    columns = [quote_block.get(name) for name in ("open", "high", "low", "close")]
    if not all(isinstance(column, list) and len(column) == len(times) for column in columns):
        return []
    bars = []
    for index, moment in enumerate(times):
        if isinstance(moment, bool) or not isinstance(moment, int) or moment < 0:
            continue
        values = [_price(column[index]) for column in columns]
        if any(value is None for value in values):
            continue  # a gap (no trades in that bar)
        o, h, l, c = values  # type: ignore[misc]
        bars.append((moment, o, max(o, h, l, c), min(o, h, l, c), c))
    bars.sort(key=lambda bar: bar[0])
    return bars


def merge_bars(bars: list, size: int, utc_offset: int) -> list:
    """Merge ``size`` hourly bars into one, counting from each exchange-local day's first bar."""
    if size <= 1:
        return list(bars)
    merged: list = []
    group: list = []
    group_day = None
    for bar in bars:
        day = (bar[0] + utc_offset) // 86400
        if group and (day != group_day or len(group) == size):
            merged.append(_combine(group))
            group = []
        group_day = day
        group.append(bar)
    if group:
        merged.append(_combine(group))
    return merged


def _combine(group: list) -> tuple:
    return (group[0][0], group[0][1], max(bar[2] for bar in group), min(bar[3] for bar in group), group[-1][4])


def previous_close(meta: dict, bars: list, interval: str, utc_offset: int) -> float | None:
    """The close the change is measured against: the previous trading day's close."""
    stated = _price(meta.get("previousClose"))
    if stated is not None and stated > 0:
        return stated
    if not bars:
        return None
    if interval in ("1d", "1wk"):
        # Daily bars: the bar before the last. Weekly bars: the previous week's close.
        return bars[-2][4] if len(bars) >= 2 else None
    last_day = (bars[-1][0] + utc_offset) // 86400
    for bar in reversed(bars):
        if (bar[0] + utc_offset) // 86400 < last_day:
            return bar[4]
    return None


def build_trading(
    data: object,
    *,
    symbols: list[str],
    selected: int,
    timeframe: str,
    name: str,
    updated: int,
) -> dict:
    """Turn a Yahoo chart answer into the ``info.trading`` fields."""
    if not isinstance(data, dict) or not isinstance(data.get("chart"), dict):
        raise FeedError("Yahoo Finance sent something that is not a chart")
    chart = data["chart"]
    results = chart.get("result")
    if not isinstance(results, list) or not results or not isinstance(results[0], dict):
        error = chart.get("error")
        detail = latin_text(error.get("description"), 120) if isinstance(error, dict) else ""
        raise FeedError(f"Yahoo Finance has no chart for this symbol{': ' + detail if detail else ''}")
    result = results[0]
    meta = result.get("meta") if isinstance(result.get("meta"), dict) else {}
    interval, _range, merge, _long = TIMEFRAMES[timeframe]
    offset = meta.get("gmtoffset")
    utc_offset = offset if isinstance(offset, int) and not isinstance(offset, bool) and abs(offset) <= 18 * 3600 else 0
    bars = merge_bars(_bars(result), merge, utc_offset)
    price = _price(meta.get("regularMarketPrice"))
    if price is None and bars:
        price = bars[-1][4]
    if price is None:
        raise FeedError("Yahoo Finance sent no price")
    base = previous_close(meta, bars, interval, utc_offset)
    return chart_fields(bars, price, base, symbols=symbols, selected=selected, timeframe=timeframe,
                        name=name or meta.get("shortName") or meta.get("longName"), updated=updated)


def chart_fields(
    bars: list,
    price: float,
    base: float | None,
    *,
    symbols: list[str],
    selected: int,
    timeframe: str,
    name: object,
    updated: int,
) -> dict:
    """The ``info.trading`` fields for a chart, whichever source it came from."""
    decimals = decimals_for(price)
    fields = base_fields(symbols, selected, timeframe, updated)
    fields.update({
        "name": latin_text(name, NAME_BYTES),
        "price": format_price(price, decimals),
        "change": "",
        "changePercent": "",
        "up": True,
        "candles": [
            {"o": _round_price(o, decimals), "h": _round_price(h, decimals),
             "l": _round_price(l, decimals), "c": _round_price(c, decimals)}
            for _, o, h, l, c in bars[-CANDLES:]
        ],
    })
    if base is not None and base > 0:
        difference = price - base
        fields["change"] = format_change(difference, decimals)
        fields["changePercent"] = format_percent(100.0 * difference / base)
        fields["up"] = difference >= 0
    return fields


def base_fields(symbols: list[str], selected: int, timeframe: str, updated: int) -> dict:
    """The fields every trading message carries, also when there is no chart."""
    return {
        "updated": max(0, int(updated)),
        "symbols": [
            {"id": latin_text(symbol, ID_BYTES, "?"), "label": latin_text(symbol, LABEL_BYTES, "?")}
            for symbol in symbols[:MAX_SYMBOLS]
        ],
        "selected": selected if 0 <= selected < len(symbols) else 0,
        "timeframes": list(TIMEFRAME_ORDER),
        "timeframe": TIMEFRAME_ORDER.index(timeframe),
        "timeframeName": TIMEFRAMES[timeframe][3],
        "name": "",
        "price": "",
        "change": "",
        "changePercent": "",
        "up": True,
        "candles": [],
    }


def request_url(yahoo: str, timeframe: str) -> str:
    interval, period, _merge, _name = TIMEFRAMES[timeframe]
    return API_URL + quote(yahoo, safe="=") + "?" + urlencode({"interval": interval, "range": period})


# -- the fallback: Binance public market data ----------------------------------------

BINANCE_URL = "https://data-api.binance.vision/api/v3/klines"
FALLBACK_SOURCES = ("binance", "none")
YAHOO_PAUSE_LIMITED = 1800.0  # Yahoo answered HTTP 429: leave it alone this long
YAHOO_PAUSE_FAILED = 300.0  # any other failed Yahoo request

# Timeframe chip -> (Binance interval, candles asked for). 15m asks for 100 so the
# previous UTC day's last close is in the answer (the change is measured against it).
BINANCE_TIMEFRAMES: dict[str, tuple[str, int]] = {
    "1m": ("1m", CANDLES),
    "15m": ("15m", 100),
    "1H": ("1h", CANDLES),
    "4H": ("4h", CANDLES),
    "1D": ("1d", CANDLES),
    "1W": ("1w", CANDLES),
}
# Not the same instrument, so the name says what it really is.
BINANCE_TABLE: dict[str, tuple[str, str]] = {
    "XAUUSD": ("PAXGUSDT", "Gold (PAXG token)"),
    "GOLD": ("PAXGUSDT", "Gold (PAXG token)"),
    "EURUSD": ("EURUSDT", "Euro (EUR/USDT)"),
}
_BINANCE_PAIR = re.compile(r"[A-Z0-9]{2,20}")
_DECIMAL = re.compile(r"-?[0-9]{1,12}(?:\.[0-9]{1,12})?")


def binance_symbol(symbol: str, overrides: dict | None = None) -> tuple[str, str] | None:
    """(Binance pair, display name) for a TradingView-style symbol; None when it has none."""
    bare = bare_symbol(symbol)
    for key in (symbol.strip().upper() if isinstance(symbol, str) else "", bare):
        if not key or key not in (overrides or {}):
            continue
        mapped = (overrides or {})[key]
        pair, name = (mapped.get("pair"), mapped.get("name")) if isinstance(mapped, dict) else (mapped, "")
        if pair is None or pair == "":
            return None  # the user turned the fallback off for this symbol
        if isinstance(pair, str) and _BINANCE_PAIR.fullmatch(pair.strip().upper()):
            pair = pair.strip().upper()
            return pair, name.strip() if isinstance(name, str) and name.strip() else pair
    if bare in BINANCE_TABLE:
        return BINANCE_TABLE[bare]
    for quote_currency in ("USDT", "USD"):
        base = bare[: -len(quote_currency)]
        if bare.endswith(quote_currency) and base in CRYPTO:
            return f"{base}USDT", f"{base}/USDT"
    return None


def binance_url(pair: str, timeframe: str) -> str:
    interval, limit = BINANCE_TIMEFRAMES[timeframe]
    return BINANCE_URL + "?" + urlencode({"symbol": pair, "interval": interval, "limit": limit})


def binance_day_url(pair: str) -> str:
    """Yesterday's and today's daily candle: the close the 1m chart's change is measured against."""
    return BINANCE_URL + "?" + urlencode({"symbol": pair, "interval": "1d", "limit": 2})


def binance_day_close(data: object, today: int) -> float | None:
    """The previous UTC day's close from a two-candle daily answer (``today`` = days since 1970)."""
    if not isinstance(data, list):
        return None
    rows = [row for row in data if isinstance(row, list) and len(row) >= 5
            and isinstance(row[0], int) and not isinstance(row[0], bool)]
    for row in reversed(rows):
        if row[0] // 86_400_000 < today:
            close = _decimal(row[4])
            return close if close is not None and close > 0 else None
    return None


def _decimal(value: object) -> float | None:
    """Binance sends prices as decimal strings ("4112.46000000")."""
    if isinstance(value, str) and _DECIMAL.fullmatch(value):
        return _price(float(value))
    return _price(value)


def build_binance(
    data: object,
    *,
    symbols: list[str],
    selected: int,
    timeframe: str,
    name: str,
    updated: int,
    day_close: float | None = None,
) -> dict:
    """Turn a Binance klines answer into the ``info.trading`` fields (the same as from Yahoo).

    ``day_close``: the previous UTC day's close, used when the candles do not
    reach back to it (the 1m chart)."""
    if isinstance(data, dict) and "msg" in data:
        raise FeedError(f"Binance has no chart for this pair: {latin_text(data.get('msg'), 120)}")
    if not isinstance(data, list):
        raise FeedError("Binance sent something that is not a list of candles")
    bars = []
    for row in data:
        if not isinstance(row, list) or len(row) < 5:
            continue
        moment = row[0]
        if isinstance(moment, bool) or not isinstance(moment, int) or moment < 0:
            continue
        values = [_decimal(value) for value in row[1:5]]
        if any(value is None for value in values):
            continue
        o, h, l, c = values  # type: ignore[misc]
        bars.append((moment // 1000, o, max(o, h, l, c), min(o, h, l, c), c))
    bars.sort(key=lambda bar: bar[0])
    if not bars:
        raise FeedError("Binance sent no candles for this pair")
    # Binance's days are UTC days: intraday frames compare with the previous UTC
    # day's last close, 1D with the day before, 1W with the week before.
    base = previous_close({}, bars, TIMEFRAMES[timeframe][0], 0)
    if base is None:
        base = day_close
    return chart_fields(bars, bars[-1][4], base, symbols=symbols, selected=selected, timeframe=timeframe,
                        name=name, updated=updated)


# -- the feed ------------------------------------------------------------------------


class TradingFeed(Feed):
    kind = "trading"
    DEFAULTS = {
        "enabled": True,
        "symbols": list(DEFAULT_SYMBOLS),
        "watchlist_file": "",
        "yahoo_map": {},
        "selected_symbol": DEFAULT_SYMBOLS[0],
        "timeframe": "1H",
        "active_interval_seconds": 60,
        "idle_interval_seconds": 900,
        "minute_interval_seconds": 20,
        "fallback_source": "binance",
        "binance_map": {},
    }
    interval = 900.0
    retry_initial = 30.0
    retry_max = 900.0
    refresh_gap = MIN_REQUEST_GAP
    slow_after = 40.0

    def __init__(
        self,
        logger: Logger | None = None,
        *,
        fetch: Fetch | None = None,
        wall: Callable[[], float] = time.time,
        clock: Callable[[], float] = time.monotonic,
        sleep: Callable[[float], None] = time.sleep,
    ) -> None:
        super().__init__(logger)
        self._fetch: Fetch = fetch or (lambda url: get_json(
            url, timeout=REQUEST_TIMEOUT, max_bytes=MAX_RESPONSE_BYTES, user_agent=BROWSER_USER_AGENT))
        self._wall = wall
        self._clock = clock
        self._sleep = sleep
        self._lock = threading.Lock()  # the selection is changed on the Qt thread, read on the worker
        self._last_request: dict[str, float] = {}  # host -> last request (monotonic)
        self._yahoo_paused_until: float | None = None  # worker thread only
        self._yahoo_problem = ""  # the failure that paused Yahoo, as last logged
        self._asked_at: float | None = None  # last display request (monotonic)
        self._watchlist_stamp: tuple | None = None
        self._watchlist: list[str] = []
        self._watchlist_problem = ""
        self.active_interval = 60.0
        self.idle_interval = 900.0
        self.minute_interval = 20.0
        self._day_closes: dict[str, tuple[int, float | None, float]] = {}  # pair -> (UTC day, close, retry at)
        self.symbols: list[str] = list(DEFAULT_SYMBOLS)
        self.overrides: dict = {}
        self.fallback = "binance"
        self.binance_overrides: dict = {}
        self.selected_symbol = DEFAULT_SYMBOLS[0]
        self.timeframe = "1H"
        self.configure(self.settings)

    # -- settings ----------------------------------------------------------------------

    def configure(self, settings: dict) -> None:
        self.settings = settings
        self.active_interval = self._number_setting("active_interval_seconds", 15.0, 3600.0)
        self.idle_interval = self._number_setting("idle_interval_seconds", 60.0, 86400.0)
        self.minute_interval = self._number_setting("minute_interval_seconds", 15.0, 300.0)
        self.interval = self.idle_interval
        overrides = settings.get("yahoo_map")
        self.overrides = {
            str(key).strip().upper(): value for key, value in overrides.items()
            if isinstance(key, str) and isinstance(value, str)
        } if isinstance(overrides, dict) else {}
        source = settings.get("fallback_source")
        source = source.strip().lower() if isinstance(source, str) else ""
        self.fallback = source if source in FALLBACK_SOURCES else self.DEFAULTS["fallback_source"]
        pairs = settings.get("binance_map")
        self.binance_overrides = {
            key.strip().upper(): value for key, value in pairs.items()
            if isinstance(key, str) and (value is None or isinstance(value, (str, dict)))
        } if isinstance(pairs, dict) else {}
        symbols = clean_symbols(settings.get("symbols"))
        with self._lock:
            self.symbols = symbols if isinstance(settings.get("symbols"), list) else list(DEFAULT_SYMBOLS)
            chosen = bare_symbol(settings.get("selected_symbol"))
            self.selected_symbol = chosen or (self.symbols[0] if self.symbols else "")
            timeframe = settings.get("timeframe")
            self.timeframe = timeframe if timeframe in TIMEFRAMES else "1H"
        self._watchlist_stamp = None  # read the watchlist file again

    def _watchlist_path(self) -> Path | None:
        value = self.settings.get("watchlist_file")
        if not isinstance(value, str) or not value.strip():
            return None
        return Path(os.path.expanduser(value.strip()))

    def _current_symbols(self) -> list[str]:
        """The watchlist file's symbols when it is set and readable, otherwise ``symbols``. Worker thread."""
        path = self._watchlist_path()
        if path is None:
            return list(self.symbols)
        try:
            status = path.stat()
            stamp = (status.st_mtime_ns, status.st_size)
            if stamp != self._watchlist_stamp:
                if status.st_size > WATCHLIST_MAX_BYTES:
                    raise ValueError("it is too large")
                self._watchlist = parse_watchlist(path.read_text(encoding="utf-8", errors="replace"))[:MAX_SYMBOLS]
                self._watchlist_stamp = stamp
                if not self._watchlist:
                    raise ValueError("it holds no symbols")
                if self._watchlist_problem:
                    self._log("Info feed trading: the watchlist file is readable again")
                self._watchlist_problem = ""
            if self._watchlist:
                return list(self._watchlist)
            raise ValueError("it holds no symbols")
        except (OSError, ValueError) as error:
            problem = str(error) if isinstance(error, ValueError) else "it cannot be read"
            if problem != self._watchlist_problem:
                self._watchlist_problem = problem
                self._log(f"Info feed trading: the watchlist file is not used ({problem}); using the symbols list")
            return list(self.symbols)

    # -- timing ------------------------------------------------------------------------

    def requested(self) -> None:
        self._asked_at = self._clock()

    def watching(self) -> bool:
        asked = self._asked_at
        return asked is not None and self._clock() - asked < ACTIVE_WINDOW

    def next_interval(self) -> float:
        if not self.watching():
            return self.idle_interval
        with self._lock:
            timeframe = self.timeframe
        asked = self._asked_at
        if timeframe == MINUTE_TIMEFRAME and asked is not None and self._clock() - asked < MINUTE_WINDOW:
            return min(self.minute_interval, self.active_interval)
        return self.active_interval

    # -- display requests --------------------------------------------------------------

    def handle_action(self, verb: str, args: tuple[str, ...], locked: bool) -> str | None:
        if verb == "symbol":
            symbols = self._last_symbols()
            index = index_argument(args, len(symbols))
            if index is None:
                return "not_found"
            self.requested()
            with self._lock:
                self.selected_symbol = symbols[index]
            self.remember("selected_symbol", symbols[index])
            return "performed"
        if verb == "tf":
            index = index_argument(args, len(TIMEFRAME_ORDER))
            if index is None:
                return "not_found"
            self.requested()
            with self._lock:
                self.timeframe = TIMEFRAME_ORDER[index]
            self.remember("timeframe", self.timeframe)
            return "performed"
        return None

    def _last_symbols(self) -> list[str]:
        """The symbol list the display was last shown (the watchlist file as last read)."""
        if self._watchlist_path() is not None and self._watchlist and not self._watchlist_problem:
            return list(self._watchlist)
        return list(self.symbols)

    # -- collecting --------------------------------------------------------------------

    def _wait_for_gap(self, host: str) -> None:
        last = self._last_request.get(host)
        if last is not None:
            wait = last + MIN_REQUEST_GAP - self._clock()
            if wait > 0:
                self._sleep(min(wait, MIN_REQUEST_GAP))
        self._last_request[host] = self._clock()

    def _yahoo_pause_left(self) -> float:
        until = self._yahoo_paused_until
        return max(0.0, until - self._clock()) if until is not None else 0.0

    def _pause_yahoo(self, error: FeedError) -> None:
        problem = str(error)
        pause = YAHOO_PAUSE_LIMITED if "HTTP 429" in problem else YAHOO_PAUSE_FAILED
        self._yahoo_paused_until = self._clock() + pause
        if problem != self._yahoo_problem:
            self._yahoo_problem = problem
            meanwhile = (", symbols with a Binance pair are charted from Binance meanwhile"
                         if self.fallback == "binance" else "")
            self._log(f"Info feed trading: {problem}; Yahoo Finance is paused for {pause / 60:g} min{meanwhile}")

    def _fetch_yahoo(self, yahoo: str, timeframe: str) -> object:
        """Yahoo's chart answer; raises FeedError (and pauses Yahoo) when the request fails."""
        left = self._yahoo_pause_left()
        if left > 0:
            raise FeedError(f"{self._yahoo_problem or 'Yahoo Finance failed'} "
                            f"(not asked again for {math.ceil(left / 60)} min)")
        self._wait_for_gap("yahoo")
        try:
            data = self._fetch(request_url(yahoo, timeframe))
        except FeedError as error:
            self._pause_yahoo(error)
            raise
        if self._yahoo_problem:
            self._yahoo_problem = ""
            self._log("Info feed trading: Yahoo Finance answers again")
        return data

    def collect(self) -> dict:
        symbols = self._current_symbols()
        with self._lock:
            chosen, timeframe = self.selected_symbol, self.timeframe
        selected = symbols.index(chosen) if chosen in symbols else 0
        if not symbols:
            return base_fields([], 0, timeframe, int(self._wall()))
        symbol = symbols[selected]
        yahoo, name = yahoo_symbol(symbol, self.overrides)
        fallback = binance_symbol(symbol, self.binance_overrides) if self.fallback == "binance" else None
        try:
            data = self._fetch_yahoo(yahoo, timeframe)
        except FeedError as error:
            if fallback is None:
                raise
            problem = str(error)
        else:
            return build_trading(
                data, symbols=symbols, selected=selected, timeframe=timeframe, name=name, updated=int(self._wall())
            )
        pair, label = fallback
        self._wait_for_gap("binance")
        try:
            data = self._fetch(binance_url(pair, timeframe))
        except FeedError as error:
            raise FeedError(f"{problem}; the fallback {pair} failed too: {error}") from None
        day_close = self._binance_day_close(pair) if timeframe == MINUTE_TIMEFRAME else None
        return build_binance(
            data, symbols=symbols, selected=selected, timeframe=timeframe, name=label, updated=int(self._wall()),
            day_close=day_close,
        )

    def _binance_day_close(self, pair: str) -> float | None:
        """The previous UTC day's close of ``pair``: asked once per UTC day, a failure retried after 5 min."""
        now = self._wall()
        today = int(now // 86400)
        known = self._day_closes.get(pair)
        if known is not None and known[0] == today and (known[1] is not None or now < known[2]):
            return known[1]
        self._wait_for_gap("binance")
        try:
            close = binance_day_close(self._fetch(binance_day_url(pair)), today)
        except FeedError:
            close = None
        if len(self._day_closes) > 2 * MAX_SYMBOLS:
            self._day_closes.clear()
        self._day_closes[pair] = (today, close, now + 300.0)
        return close
