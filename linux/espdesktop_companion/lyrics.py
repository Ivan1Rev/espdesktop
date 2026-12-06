"""Spotify lyrics for the custom display firmware (V2 phase P5).

The display asks with ``action.invoke`` ``spotify.lyrics.<generation>``; the
Spicetify extension fetches the song's lyrics (Spotify's own, else LRCLIB) and
this module turns them into ``now_playing.lyrics`` frames the panel can draw:

* Only characters the panel's lyric fonts can draw are kept (Roboto 22 and
  Roboto Light 34 with ``common/assets/text_glyphs.yaml``: Latin, Greek,
  Cyrillic and common punctuation). Typographic quotes, dashes and the
  ellipsis become plain ones, control characters go, spaces collapse.
* Each line is at most 96 bytes of UTF-8, cut on a word boundary with "…".
* A line with nothing drawable left becomes "..." (the fonts have no "♪").
* If fewer than half of the lines with letters survive as readable text the
  answer is ``unsupported`` instead of a screen of dots.
* At most 400 lines; frames of at most 64 lines that each fit the 16,384-byte
  text-frame limit, ``offset`` = index of the frame's first line.
"""
from __future__ import annotations

import json
import re
import unicodedata
from dataclasses import dataclass
from typing import Iterable

from .protocol import PROTOCOL_VERSION, MAXIMUM_TEXT_FRAME_BYTES, utf8_length

FEATURE = "now_playing_lyrics"
MESSAGE_TYPE = "now_playing.lyrics"
MAX_LINES = 400
MAX_LINE_BYTES = 96
MAX_FRAME_LINES = 64
MAX_TIME_MS = 86_400_000
PLACEHOLDER = "..."
CUT_MARK = "…"  # in the fonts

# Mirror of common/assets/text_glyphs.yaml (the glyph list of both lyric fonts;
# test_lyrics.py checks it against the file).
TEXT_GLYPHS = (
    " ",
    "!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~",
    "¡¿ÀÁÂÃÄÅÆĄĂÇĆČĎĐÈÉÊËĘĚĞÌÍÎÏİĹĽŁŃŇÑÒÓÔÕÖŐØŔŘŚŞȘŠȚŤÙÚÛÜŮŰÝŹŻŽÞßàáâãäåæąăçćčďđèéêëęěğìíîïıĺľłńňñòóôõöőøŕřśşșšťțùúûüůűýźżžþÿ",
    "ЁЂЃЄЅІЇЈЉЊЋЌЎЏҐАБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмнопрстуфхцчшщъыьэюяёђѓєѕіїјљњћќўџґ",
    "ΑΆΒΓΔΕΈΖΗΉΘΙΊΪΚΛΜΝΞΟΌΠΡΣΤΥΎΫΦΧΨΩΏαάβγδεέζηήθιίϊΐκλμνξοόπρσςτυύϋΰφχψωώ",
    "—–…·°•€£¥¢µ¹²³¼½¾ªº«»‘’‚‛“”„′″‹›©®™¬¯±×÷",
)
GLYPHS = frozenset("".join(TEXT_GLYPHS))

# Typographic marks to plain ones (the brief: quotes, dashes, ellipsis).
_PLAIN = {
    "‘": "'", "’": "'", "‚": "'", "‛": "'", "′": "'", "ʼ": "'", "´": "'",
    "`": "'",
    "“": '"', "”": '"', "„": '"', "‟": '"', "″": '"',
    "‐": "-", "‑": "-", "‒": "-", "–": "-", "—": "-", "―": "-", "−": "-",
    "…": "...",
}
_SPACES = re.compile(r"[\s   -​  　﻿]+")
_CONTROL = re.compile("[\x00-\x1f\x7f-\x9f\ud800-\udfff]")


@dataclass(frozen=True)
class LyricsLine:
    t: int | None  # start in ms (synced lyrics), None for plain text
    text: str


@dataclass(frozen=True)
class Prepared:
    state: str            # "ok", "none" or "unsupported"
    synced: bool
    lines: tuple[LyricsLine, ...]


def _letters(text: str) -> int:
    return sum(1 for char in text if char.isalpha())


def drawable(text: str) -> str:
    """Only what the fonts can draw: typographic marks made plain, the rest dropped, spaces collapsed."""
    text = unicodedata.normalize("NFC", text)
    text = _CONTROL.sub(" ", text)
    text = "".join(_PLAIN.get(char, char) for char in text)
    text = _SPACES.sub(" ", text)
    text = "".join(char for char in text if char in GLYPHS)
    return " ".join(text.split())


def cut(text: str, maximum_bytes: int = MAX_LINE_BYTES) -> str:
    """At most ``maximum_bytes`` of UTF-8; a longer line ends at a word boundary with "…"."""
    if utf8_length(text) <= maximum_bytes:
        return text
    room = maximum_bytes - utf8_length(CUT_MARK)
    kept: list[str] = []
    used = 0
    for char in text:
        size = utf8_length(char)
        if used + size > room:
            break
        kept.append(char)
        used += size
    head = "".join(kept)
    space = head.rfind(" ")
    if space >= len(head) // 2:  # a word boundary not too far back
        head = head[:space]
    return head.rstrip(" ,;:-") + CUT_MARK


def clean_line(text: str) -> str:
    cleaned = cut(drawable(text))
    return cleaned if any(char.isalnum() for char in cleaned) or _visible(cleaned) else PLACEHOLDER


def _visible(text: str) -> bool:
    # Punctuation alone ("?!") is still something to show; dots and spaces are not.
    return any(not char.isspace() and char not in ".…" for char in text)


def _readable(original: str, cleaned: str) -> bool:
    letters = _letters(original)
    return letters == 0 or _letters(cleaned) * 2 >= letters


def prepare(lines: Iterable[LyricsLine], synced: bool) -> Prepared:
    """Sanitise lines from the extension for the panel."""
    raw = list(lines)
    if synced:
        timed = [line for line in raw if line.t is not None]
        if not timed:
            synced = False
        else:
            raw = sorted(timed, key=lambda line: line.t)  # stable: equal times keep their order
    out: list[LyricsLine] = []
    with_letters = 0
    readable = 0
    for line in raw:
        cleaned = clean_line(line.text)
        if _letters(line.text):
            with_letters += 1
            if _readable(line.text, cleaned):
                readable += 1
        if not synced and cleaned == PLACEHOLDER:
            continue  # blank lines between verses of plain text
        t = None
        if synced:
            t = int(min(max(line.t or 0, 0), MAX_TIME_MS))
        out.append(LyricsLine(t, cleaned))
    if with_letters == 0 or not out:
        return Prepared("none", False, ())
    if readable * 2 < with_letters:
        return Prepared("unsupported", False, ())
    # Synced lyrics often end with an empty gap line: no use at the end.
    while out and out[-1].text == PLACEHOLDER:
        out.pop()
    return Prepared("ok", synced, tuple(out[:MAX_LINES]))


def encoded_size(fields: dict) -> int:
    message = {"protocol": PROTOCOL_VERSION, "type": MESSAGE_TYPE, **fields}
    return len(json.dumps(message, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))


def answer(generation: int, state: str) -> dict:
    """A frame without lines: "none", "unsupported" or "loading"."""
    return {"generation": generation, "state": state, "synced": False, "total": 0, "offset": 0, "lines": []}


def frames(generation: int, prepared: Prepared, maximum_bytes: int = MAXIMUM_TEXT_FRAME_BYTES) -> list[dict]:
    """The now_playing.lyrics frames for one song, in order."""
    if prepared.state != "ok" or not prepared.lines:
        return [answer(generation, prepared.state if prepared.state != "ok" else "none")]
    total = len(prepared.lines)
    result: list[dict] = []
    offset = 0
    while offset < total:
        fields = {"generation": generation, "state": "ok", "synced": prepared.synced, "total": total,
                  "offset": offset, "lines": []}
        while offset + len(fields["lines"]) < total and len(fields["lines"]) < MAX_FRAME_LINES:
            line = prepared.lines[offset + len(fields["lines"])]
            item = {"t": line.t, "text": line.text} if prepared.synced else {"text": line.text}
            fields["lines"].append(item)
            if encoded_size(fields) > maximum_bytes:
                fields["lines"].pop()
                break
        if not fields["lines"]:
            raise ValueError("a lyrics line does not fit a text frame")
        result.append(fields)
        offset += len(fields["lines"])
    return result


def parse_lrc(text: str) -> list[LyricsLine]:
    """LRC text ("[mm:ss.xx] words", several stamps per line allowed); used by tests and tools."""
    stamp = re.compile(r"\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\]")
    out: list[LyricsLine] = []
    for row in text.splitlines():
        stamps = list(stamp.finditer(row))
        if not stamps or stamps[0].start() != 0:
            continue
        words = row[stamps[-1].end():].strip()
        for match in stamps:
            fraction = match.group(3) or "0"
            ms = int(match.group(1)) * 60000 + int(match.group(2)) * 1000 + int(fraction.ljust(3, "0")[:3])
            out.append(LyricsLine(ms, words))
    out.sort(key=lambda line: line.t or 0)
    return out
