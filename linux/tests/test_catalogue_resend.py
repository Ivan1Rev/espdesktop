"""Phase P11: the catalogue goes out again only when it really changed (a resend makes the display refresh
every card), except on connect and when the display asks for it."""
from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_feeds_wiring as wiring  # noqa: E402

STOCK_FIRMWARE = wiring.STOCK_FIRMWARE
_Base = wiring.InfoFeedWiringTests


class CatalogueResendTests(unittest.TestCase):
    # The wiring tests' client set-up and helpers, without their tests.
    setUpClass = classmethod(lambda cls: wiring.application())
    setUp = _Base.setUp
    messages = _Base.messages
    types = _Base.types
    authenticate = _Base.authenticate

    def pages(self) -> list[dict]:
        return [message for message in self.messages() if message["type"] == "catalogue.page"]

    def test_connect_sends_then_identical_catalogues_are_skipped(self) -> None:
        self.authenticate(STOCK_FIRMWARE)
        self.assertEqual(len(self.pages()), 1)
        self.connection.texts.clear()
        self.assertFalse(self.client._send_catalogue())
        self.client.refresh_catalogue()
        self.assertEqual(self.pages(), [])

    def test_a_changed_catalogue_is_sent(self) -> None:
        self.authenticate(STOCK_FIRMWARE)
        self.connection.texts.clear()
        self.client.capability_version = 99
        with mock.patch.object(self.client, "_audio_inputs", [{"id": "input.level.abc", "label": "Mic"}]), \
                mock.patch.object(self.client_module.audio, "INPUT_LEVEL_VERSION", 0):
            self.assertTrue(self.client._send_catalogue())
            self.assertFalse(self.client._send_catalogue())
        pages = self.pages()
        self.assertEqual(len(pages), 1)
        self.assertIn({"id": "input.level.abc", "label": "Mic"}, pages[0]["items"])

    def test_the_display_asking_and_a_new_connection_always_get_it(self) -> None:
        self.authenticate(STOCK_FIRMWARE)
        self.connection.texts.clear()
        self.client._on_text(json.dumps(self.client.protocol.message("catalogue.request")))
        self.assertEqual(len(self.pages()), 1)
        self.connection.texts.clear()
        self.authenticate(STOCK_FIRMWARE)
        self.assertEqual(len(self.pages()), 1)


del _Base  # not collected again from this module


if __name__ == "__main__":
    unittest.main()
