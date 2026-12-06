"""Dry run of the info feeds: collect once and print the message each would send.

    python3 -m espdesktop_companion.feeds                 # every feed
    python3 -m espdesktop_companion.feeds weather perf    # only these
    python3 -m espdesktop_companion.feeds --samples 3 perf

Nothing is sent to a display, no file is written and the running companion is
not touched. The settings come from feeds.json (read only; defaults when it
does not exist yet). ``weather`` makes one request to the weather service.
"""
from __future__ import annotations

import argparse
import json
import sys
import time

from ..config import config_directory
from ..protocol import PROTOCOL_VERSION, Protocol
from . import CONFIG_FILENAME, FeedsConfig, contract_accepts, default_feeds, undeclared_fields


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python3 -m espdesktop_companion.feeds", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kinds", nargs="*", help="feeds to run (default: all)")
    parser.add_argument("--config", help="feeds.json to read (default: the companion's own)")
    parser.add_argument("--samples", type=int, default=2,
                        help="samples to take from a streaming feed such as perf (default 2: rates need two)")
    args = parser.parse_args(argv)

    def note(message: str) -> None:
        print(f"# {message}", file=sys.stderr, flush=True)

    feeds = {feed.kind: feed for feed in default_feeds(logger=note)}
    unknown = [kind for kind in args.kinds if kind not in feeds]
    if unknown:
        parser.error(f"no such feed: {', '.join(unknown)} (there are: {', '.join(feeds)})")
    path = args.config or str(config_directory() / CONFIG_FILENAME)
    config = FeedsConfig(path, logger=note)
    for feed in feeds.values():
        config.register(feed.kind, feed.DEFAULTS)
    config.load(create=False)
    protocol = Protocol.load()
    failed = False
    for kind in args.kinds or list(feeds):
        feed = feeds[kind]
        settings = config.section(kind)
        feed.configure(settings)
        if settings.get("enabled") is False:
            note(f"{kind}: switched off in {path} (collected anyway for this dry run)")
        feed.activate()
        try:
            rounds = max(1, args.samples) if feed.live else 1
            for sample in range(rounds):
                if sample:
                    time.sleep(feed.interval)
                try:
                    fields = feed.collect()
                except Exception as error:  # noqa: BLE001 - report it and go on with the next feed
                    failed = True
                    print(f"{feed.message_type}: FAILED: {error}")
                    break
                message = {"protocol": PROTOCOL_VERSION, "type": feed.message_type, "generation": sample + 1, **fields}
                text = json.dumps(message, ensure_ascii=False, separators=(",", ":"))
                accepted = contract_accepts(protocol, feed.message_type, {"generation": sample + 1, **fields})
                extra = undeclared_fields(protocol, feed.message_type, fields)
                verdict = "fits the contract" if accepted and not extra else "DOES NOT FIT THE CONTRACT"
                if extra:
                    verdict += f" (not declared: {', '.join(extra)})"
                failed = failed or not accepted or bool(extra)
                print(f"{feed.message_type}: {len(text.encode('utf-8'))} bytes, {verdict}")
                print(text)
        finally:
            feed.close()
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
