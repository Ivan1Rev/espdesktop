"""A small, bounded HTTPS GET for feed collectors (worker threads only).

Every request has a total time limit and a size limit, follows redirects only
to other https addresses, and identifies itself with a plain generic
User-Agent: no personal details ever leave the computer in a header.
"""
from __future__ import annotations

import json
import time
import urllib.error
import urllib.request
from typing import Any, Callable
from urllib.parse import urlsplit

from .base import FeedError

USER_AGENT = "weather-widget/1.0"
DEFAULT_TIMEOUT = 10.0
DEFAULT_MAX_BYTES = 262144
_CHUNK = 16384


class _HttpsOnlyRedirects(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: D102 - urllib's signature
        if urlsplit(newurl).scheme != "https":
            raise urllib.error.HTTPError(newurl, code, "redirect away from https refused", headers, fp)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def _open(request: urllib.request.Request, timeout: float):
    return urllib.request.build_opener(_HttpsOnlyRedirects).open(request, timeout=timeout)


def get_bytes(
    url: str,
    *,
    timeout: float = DEFAULT_TIMEOUT,
    max_bytes: int = DEFAULT_MAX_BYTES,
    user_agent: str = USER_AGENT,
    accept: str = "application/json",
    opener: Callable[[urllib.request.Request, float], Any] | None = None,
    clock: Callable[[], float] = time.monotonic,
) -> bytes:
    """Body of ``url``. Raises FeedError for anything but a complete 200 answer in time."""
    parts = urlsplit(url)
    if parts.scheme != "https" or not parts.hostname or parts.username or parts.password:
        raise FeedError("only plain https addresses are fetched")
    host = parts.hostname
    request = urllib.request.Request(url, headers={"User-Agent": user_agent, "Accept": accept}, method="GET")
    deadline = clock() + timeout
    try:
        response = (opener or _open)(request, timeout)
        try:
            status = getattr(response, "status", 200)
            if status != 200:
                raise FeedError(f"{host} answered HTTP {status}")
            body = bytearray()
            # read1 returns after one socket read, so a server that trickles
            # bytes cannot hold the collector much past the time limit.
            read = getattr(response, "read1", None) or response.read
            while True:
                if clock() > deadline:
                    raise FeedError(f"{host} did not finish answering within {timeout:g} s")
                chunk = read(_CHUNK)
                if not chunk:
                    return bytes(body)
                body.extend(chunk)
                if len(body) > max_bytes:
                    raise FeedError(f"{host} sent more than {max_bytes} bytes")
        finally:
            close = getattr(response, "close", None)
            if close is not None:
                close()
    except FeedError:
        raise
    except urllib.error.HTTPError as error:
        code = error.code
        try:
            error.close()  # it holds the answer's connection
        except Exception:  # noqa: BLE001 - nothing to do about a failed close
            pass
        raise FeedError(f"{host} answered HTTP {code}") from None
    except (urllib.error.URLError, OSError, ValueError) as error:
        reason = getattr(error, "reason", error)
        raise FeedError(f"could not reach {host} ({reason})") from error


def get_json(url: str, **options) -> object:
    """Parsed JSON body of ``url`` (see get_bytes)."""
    body = get_bytes(url, **options)
    try:
        return json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as error:
        raise FeedError(f"{urlsplit(url).hostname} did not answer with JSON") from error
