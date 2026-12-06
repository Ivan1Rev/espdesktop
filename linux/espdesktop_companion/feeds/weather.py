"""Weather feed (``info.weather``) from Open-Meteo.

One HTTPS request per refresh to https://api.open-meteo.com/v1/forecast (no
key, no account). The only things sent are the configured coordinates (rounded
to about one kilometre), the unit and a generic User-Agent. feeds.json section:

    "weather": {"enabled": true, "label": "London", "latitude": 51.5072,
                "longitude": -0.1276, "unit": "C", "interval_seconds": 900}

The message carries the current conditions, yesterday / today / tomorrow and
six hourly entries two hours apart, starting with the current hour. Weather
codes are the WMO codes Open-Meteo reports; the display picks icon and wording.
"""
from __future__ import annotations

import calendar
import time
from datetime import date, datetime, timedelta
from typing import Callable
from urllib.parse import urlencode

from .base import Feed, FeedError, Logger, latin_text, whole
from .fetch import get_json

API_URL = "https://api.open-meteo.com/v1/forecast"
REQUEST_TIMEOUT = 10.0
MAX_RESPONSE_BYTES = 131072
LABEL_BYTES = 48
MIN_TEMPERATURE = -150
MAX_TEMPERATURE = 150
MAX_WMO_CODE = 99
DAY_OFFSETS = (-1, 0, 1)
HOUR_ENTRIES = 6
HOUR_STEP = 2
MIN_INTERVAL = 60.0
MAX_INTERVAL = 86400.0
MAX_UTC_OFFSET = 18 * 3600

Fetch = Callable[[str], object]


def request_url(latitude: float, longitude: float, unit: str) -> str:
    """The forecast request: current conditions, hourly and daily values for
    yesterday to tomorrow, in the location's own time zone.

    The coordinates are sent with two decimals (about one kilometre): enough
    for a forecast, and not anybody's exact address.
    """
    parameters = [
        ("latitude", f"{latitude:.2f}"),
        ("longitude", f"{longitude:.2f}"),
        ("current", "temperature_2m,apparent_temperature,weather_code,is_day"),
        ("hourly", "temperature_2m,weather_code,is_day"),
        ("daily", "temperature_2m_max,temperature_2m_min,weather_code,precipitation_probability_max"),
        ("past_days", "1"),
        ("forecast_days", "2"),
        ("timezone", "auto"),
    ]
    if unit == "F":
        parameters.append(("temperature_unit", "fahrenheit"))
    return API_URL + "?" + urlencode(parameters, safe=",")


def _section(data: dict, name: str) -> dict:
    value = data.get(name)
    if not isinstance(value, dict):
        raise FeedError(f"the weather service sent no {name} data")
    return value


def _series(section: dict, name: str, length: int) -> list:
    value = section.get(name)
    if not isinstance(value, list) or len(value) != length:
        raise FeedError(f"the weather service sent an incomplete {name} list")
    return value


def _local_time(value: object) -> datetime:
    """Open-Meteo local time ('2026-12-02T17:15') or date ('2026-12-02') without a zone."""
    if not isinstance(value, str) or len(value) > 32:
        raise FeedError("the weather service sent an unreadable time")
    try:
        return datetime.fromisoformat(value).replace(tzinfo=None)
    except ValueError as error:
        raise FeedError("the weather service sent an unreadable time") from error


def _temperature(value: object, what: str) -> int:
    number = whole(value, MIN_TEMPERATURE, MAX_TEMPERATURE)
    if number is None:
        raise FeedError(f"the weather service sent no {what}")
    return number


def _code(value: object, what: str) -> int:
    number = whole(value, 0, MAX_WMO_CODE)
    if number is None:
        raise FeedError(f"the weather service sent no {what}")
    return number


def _hourly_forecast(hourly: object) -> dict[datetime, tuple[int, int, bool]]:
    """Local hour -> (temperature, weather code, daylight) for every complete hourly entry.

    The hourly strip is an extra: a missing or damaged hourly block gives an
    empty result instead of failing the whole weather message.
    """
    if not isinstance(hourly, dict):
        return {}
    times = hourly.get("time")
    if not isinstance(times, list) or not times:
        return {}
    try:
        temperatures = _series(hourly, "temperature_2m", len(times))
        codes = _series(hourly, "weather_code", len(times))
        daylight = _series(hourly, "is_day", len(times))
        moments = [_local_time(value) for value in times]
    except FeedError:
        return {}
    forecast: dict[datetime, tuple[int, int, bool]] = {}
    for moment, temperature, code, day in zip(moments, temperatures, codes, daylight, strict=False):
        hour_temperature = whole(temperature, MIN_TEMPERATURE, MAX_TEMPERATURE)
        hour_code = whole(code, 0, MAX_WMO_CODE)
        if hour_temperature is not None and hour_code is not None:
            forecast[moment] = (hour_temperature, hour_code, bool(day))
    return forecast


def build_weather(
    data: object,
    *,
    label: str,
    unit: str,
    updated: int,
    hour_step: int = HOUR_STEP,
    hour_entries: int = HOUR_ENTRIES,
) -> dict:
    """Turn an Open-Meteo forecast answer into the ``info.weather`` fields.

    "Today" and the current hour come from the answer's own local time, so the
    result does not depend on this computer's clock or time zone.
    """
    if not isinstance(data, dict):
        raise FeedError("the weather service sent something that is not a forecast")
    if data.get("error"):
        reason = latin_text(data.get("reason"), 120) or "an error"
        raise FeedError(f"the weather service refused the request: {reason}")
    offset = data.get("utc_offset_seconds")
    if isinstance(offset, bool) or not isinstance(offset, int) or abs(offset) > MAX_UTC_OFFSET:
        raise FeedError("the weather service sent no time zone offset")

    def epoch(local: datetime) -> int:
        return calendar.timegm(local.timetuple()) - offset

    current = _section(data, "current")
    now_local = _local_time(current.get("time"))
    today = now_local.date()
    temperature = _temperature(current.get("temperature_2m"), "current temperature")
    feels = whole(current.get("apparent_temperature"), MIN_TEMPERATURE, MAX_TEMPERATURE)
    code = _code(current.get("weather_code"), "current weather code")
    is_day = bool(current.get("is_day"))

    daily = _section(data, "daily")
    dates = daily.get("time")
    if not isinstance(dates, list) or not dates:
        raise FeedError("the weather service sent no daily forecast")
    highs = _series(daily, "temperature_2m_max", len(dates))
    lows = _series(daily, "temperature_2m_min", len(dates))
    day_codes = _series(daily, "weather_code", len(dates))
    rain = daily.get("precipitation_probability_max")
    if not isinstance(rain, list) or len(rain) != len(dates):
        rain = [None] * len(dates)
    by_date: dict[date, int] = {_local_time(value).date(): index for index, value in enumerate(dates)}
    days = []
    for day_offset in DAY_OFFSETS:
        index = by_date.get(today + timedelta(days=day_offset))
        if index is None:
            raise FeedError("the weather service left out yesterday, today or tomorrow")
        entry = {
            "offset": day_offset,
            "high": _temperature(highs[index], "daily high"),
            "low": _temperature(lows[index], "daily low"),
            "code": _code(day_codes[index], "daily weather code"),
        }
        chance = whole(rain[index], 0, 100)
        if chance is not None:  # the service has no rain chance for some past days
            entry["rain"] = chance
        days.append(entry)

    # The current hour first (with the current conditions, so it matches the
    # big number), then every hour_step-th hour after it.
    first = now_local.replace(minute=0, second=0, microsecond=0)
    hours = [{"time": epoch(first), "hour": first.hour, "temp": temperature, "code": code, "isDay": is_day}]
    forecast = _hourly_forecast(data.get("hourly"))
    for step in range(1, hour_entries):
        moment = first + timedelta(hours=step * hour_step)
        values = forecast.get(moment)
        if values is None:
            break  # the answer ends here, or has a gap: show the hours before it
        hours.append({
            "time": epoch(moment),
            "hour": moment.hour,
            "temp": values[0],
            "code": values[1],
            "isDay": values[2],
        })

    return {
        "updated": max(0, int(updated)),
        "location": label,
        "unit": unit,
        "temp": temperature,
        "feelsLike": temperature if feels is None else feels,
        "code": code,
        "isDay": is_day,
        "days": days,
        "hours": hours,
    }


class WeatherFeed(Feed):
    kind = "weather"
    DEFAULTS = {
        "enabled": True,
        "label": "London",
        "latitude": 51.5072,
        "longitude": -0.1276,
        "unit": "C",
        "interval_seconds": 900,
    }
    interval = 900.0
    retry_initial = 30.0
    retry_max = 1800.0
    refresh_gap = 30.0  # the display's refresh button cannot flood the weather service
    slow_after = 45.0

    def __init__(
        self,
        logger: Logger | None = None,
        *,
        fetch: Fetch | None = None,
        wall: Callable[[], float] = time.time,
    ) -> None:
        super().__init__(logger)
        self._fetch: Fetch = fetch or (
            lambda url: get_json(url, timeout=REQUEST_TIMEOUT, max_bytes=MAX_RESPONSE_BYTES)
        )
        self._wall = wall
        self.latitude = float(self.DEFAULTS["latitude"])
        self.longitude = float(self.DEFAULTS["longitude"])
        self.unit = "C"
        self.label = "London"
        self.configure(self.settings)

    def configure(self, settings: dict) -> None:
        self.settings = settings
        self.latitude = self._number_setting("latitude", -90.0, 90.0)
        self.longitude = self._number_setting("longitude", -180.0, 180.0)
        unit = settings.get("unit")
        self.unit = "F" if isinstance(unit, str) and unit.strip().upper() in ("F", "FAHRENHEIT") else "C"
        fallback = f"{self.latitude:.2f}, {self.longitude:.2f}"
        self.label = latin_text(settings.get("label"), LABEL_BYTES, fallback)
        self.interval = self._number_setting("interval_seconds", MIN_INTERVAL, MAX_INTERVAL)

    def url(self) -> str:
        return request_url(self.latitude, self.longitude, self.unit)

    def collect(self) -> dict:
        # Read the settings once: configure() never runs while this does.
        label, unit, url = self.label, self.unit, self.url()
        return build_weather(self._fetch(url), label=label, unit=unit, updated=int(self._wall()))
