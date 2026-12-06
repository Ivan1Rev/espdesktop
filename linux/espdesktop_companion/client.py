"""Pairing, authentication and the connected Companion session."""
from __future__ import annotations

import json
import socket
import sys
import time

from PyQt6.QtCore import QObject, QTimer, QUrl, Qt, pyqtSignal
from PyQt6.QtGui import QDesktopServices
from PyQt6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest

from . import audio, hyprland, media, shortcuts
from .actions import LOCK_ACTION_ID, WINDOW_CLOSE_PREFIX, ActionService
from .background import Background
from .catalogue import Catalogue
from .config import Config, Pairing
from .ha import HAEntity, HomeAssistantError, validate_ha_url
from .icons import app_icon_rgb565a8
from .icons import media_icon_rgb565a8
from .metrics import MetricsSampler
from .now_playing import BinaryTransferSlot, NowPlayingService, parse_session_features
from .protocol import (
    APP_ICON_CHUNK_BYTES,
    PROTOCOL_VERSION,
    DisplayEndpoint,
    Protocol,
    ProtocolError,
    bound,
    clean_label,
    is_hex16,
    new_nonce,
    resolve_display_address,
    sha256_hex,
    sign_auth_request,
)
from .session import lock_state, timezone_identifier
from .spotify_bridge import SpotifyBridge
from .music import MusicHub, media_config
from .mpris import MprisWatcher
from .lrclib import LrclibClient
from .websocket import WebSocketConnection, WebSocketError, WebSocketEvent

try:  # the info feeds are an add-on: a problem in them must never stop the companion
    from . import feeds as info_feeds
    _FEEDS_ERROR: BaseException | None = None
except Exception as _error:  # noqa: BLE001
    info_feeds = None  # type: ignore[assignment]
    _FEEDS_ERROR = _error

BASE_CAPABILITIES = [
    "app_icons",
    "app_icons_alpha",
    "app_icons_240",
    "url_card_focus",
]
CAPABILITIES = BASE_CAPABILITIES + ["keyboard_shortcuts_unavailable"]
WINDOW_CLOSE_CAPABILITY = "window_close"  # sent only on Hyprland; stock firmware ignores it

# Display capability versions (auth.accepted capabilityVersion), as on Windows.
SYSTEM_METRICS_VERSION = 2
DEFINITIONS_VERSION = 5
ON_DEMAND_SHORTCUTS_VERSION = 23
METRICS_INTERVAL_MS = 2000


def log(message: str) -> None:
    print(f"espdesktop: {message}", file=sys.stderr, flush=True)


def capabilities_for(capability_version: int, keyboard_shortcuts: bool,
                     window_close: bool | None = None) -> list[str]:
    """``window_close`` (closing an app's window) defaults to whether Hyprland runs."""
    values = list(BASE_CAPABILITIES)
    values.append("keyboard_shortcuts" if keyboard_shortcuts else "keyboard_shortcuts_unavailable")
    if capability_version >= ON_DEMAND_SHORTCUTS_VERSION:
        values.append("shortcut_catalogue_on_demand")
    if hyprland.running() if window_close is None else window_close:
        values.append(WINDOW_CLOSE_CAPABILITY)
    return values

PAIRING_ERRORS = {
    "pairing_expired": "The pairing window expired. Open the pairing page again.",
    "pairing_closed": "The pairing window closed. Open the pairing page again.",
    "invalid_message": "The display could not read the pairing request.",
    "invalid_code": "That code was not accepted. Check the code shown on the display.",
    "pairing_invalid_code": "That code was not accepted. Check the code shown on the display.",
    "pairing_failed": "That code was not accepted. Check the code shown on the display.",
    "pairing_throttled": "Wait a few seconds, then try the code again.",
    "already_paired": "This display is already paired. Reset its Companion pairing first.",
    "mac_update_required": "The display needs a newer Companion protocol than this app supports.",
}


class _Bridge(QObject):
    event = pyqtSignal(object)


class CompanionClient(QObject):
    stateChanged = pyqtSignal(str)
    statusChanged = pyqtSignal(str)
    notification = pyqtSignal(str, str)
    pairingChanged = pyqtSignal()
    connectedChanged = pyqtSignal(bool)
    pairingCodeFetched = pyqtSignal(str)
    haEntitiesFetched = pyqtSignal(list, str)
    haSetupFinished = pyqtSignal(str, str, str)

    def __init__(self, config: Config, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self.config = config
        self.catalogue = Catalogue(config)
        self.actions = ActionService(config, self.catalogue)
        self.protocol = Protocol.load()
        self.state = "idle"
        self.capability_version = 0
        self.locked = False
        # False until the lock state has been read; keyboard shortcuts and
        # volume changes stay blocked while it cannot be told.
        self.lock_known = False
        self._lock_unreadable_logged = False
        self.connection: WebSocketConnection | None = None
        self._bridge = _Bridge()
        self._bridge.event.connect(self._on_event, Qt.ConnectionType.QueuedConnection)
        self._connection_generation = 0
        self._network = QNetworkAccessManager(self)
        self._endpoint: DisplayEndpoint | None = None
        self._pairing_code = ""
        self._pairing_name = ""
        self._pairing_client_id = ""
        self._shown_display_error = False
        self._pending_fingerprint = ""
        self._intentional = False
        self._failures = 0
        self._auth_retry = False
        self._pairing_timer = QTimer(self)
        self._pairing_timer.setSingleShot(True)
        self._pairing_timer.setInterval(15000)
        self._pairing_timer.timeout.connect(self._pairing_timeout)
        self._reconnect_timer = QTimer(self)
        self._reconnect_timer.setSingleShot(True)
        self._reconnect_timer.timeout.connect(self.connect_saved)
        self._lock_timer = QTimer(self)
        self._lock_timer.setInterval(1000)
        self._lock_timer.timeout.connect(self._tick)
        self._ticks = 0
        self._timezone_timer = QTimer(self)
        self._timezone_timer.setInterval(60000)
        self._timezone_timer.timeout.connect(self._poll_timezone)
        self._catalogue_time = 0.0
        self._catalogue_generation = 0
        self._catalogue_sent: str | None = None  # last catalogue sent this session (see _send_catalogue)
        self._definition_generation = 0
        self._icon_generation = 0
        self._icon_queue: list[tuple[str, bytes, str]] = []
        self._icon_transfer: dict | None = None
        self._icon_timer = QTimer(self)
        self._icon_timer.setSingleShot(True)
        self._icon_timer.setInterval(12000)
        self._icon_timer.timeout.connect(self._icon_timeout)
        self._timezone = ""
        self.background = Background(self)
        # Keyboard replays run one at a time, in the order the display sent them.
        self.keyboard = Background(self, workers=1)
        self.presets = shortcuts.PresetCatalogue()
        self._shortcuts_available = shortcuts.available()
        self._focus_ids: list[str] = []
        self._focus_busy = False
        self._metrics = MetricsSampler()
        self._metrics_generation = 0
        self._metrics_busy = False
        self._metrics_timer = QTimer(self)
        self._metrics_timer.setInterval(METRICS_INTERVAL_MS)
        self._metrics_timer.timeout.connect(self._publish_metrics)
        self._audio_snapshot: audio.AudioSnapshot | None = None
        self._audio_sent: dict[str, audio.AudioValue] = {}
        self._audio_dirty: set[str] = set()
        self._audio_inputs: list[dict] = []
        self._audio_busy = False
        self._audio_again = False
        self._audio_monitor = audio.AudioMonitor(self)
        self._audio_monitor.changed.connect(self._refresh_audio)
        self._audio_timer = QTimer(self)
        self._audio_timer.setInterval(3000)
        self._audio_timer.timeout.connect(self._audio_tick)
        self._audio_ticks = 0
        self._session = 0
        # Spotify pop-up (custom firmware only): the local link to the Spotify
        # extension runs for the whole process; now_playing and album art go to
        # a display only when its auth.accepted lists "now_playing_popup".
        # App icons and album art share the one binary transfer slot.
        self.binary_slot = BinaryTransferSlot()
        self.spotify = SpotifyBridge(logger=log, parent=self)
        # Phase N15: the Music widget follows any MPRIS player too (music.py);
        # the Spotify extension stays the source for Spotify while connected.
        self.media_config = None
        try:
            self.media_config = media_config(self.config.path.parent,
                                             logger=lambda text: log(text.replace("Info feeds:", "Music:")))
        except Exception as error:  # noqa: BLE001 - defaults then
            log(f"Music: media.json unavailable: {error!r}")
        self.mpris = MprisWatcher(logger=log, parent=self)
        self.music = MusicHub(self.spotify, self.mpris, config=self.media_config,
                              lyrics=LrclibClient(logger=log, parent=self), logger=log, parent=self)
        self.now_playing = NowPlayingService(
            self.music,
            send_message=self._send_now_playing_message,
            send_binary=self._send_artwork_frame,
            slot=self.binary_slot,
            icons_pending=lambda: self._icon_transfer is not None or bool(self._icon_queue),
            logger=log,
            parent=self,
        )
        self.binary_slot.add_waiter(0, self._next_icon)
        self._spotify_started = False
        # Info feeds (custom firmware only): weather, PC performance, display
        # state. A feed collects, and info.<kind> is sent, only while the
        # connected display's auth.accepted lists the matching "info:<kind>".
        self.feeds = self._create_feeds()

    def _create_feeds(self):
        """The info feed manager, or None when the add-on cannot be set up. Starts nothing."""
        if info_feeds is None:
            log(f"Info feeds: unavailable: {_FEEDS_ERROR!r}")
            return None
        try:
            accepts, protocol = info_feeds.contract_accepts, self.protocol
            return info_feeds.FeedManager(
                info_feeds.default_feeds(logger=log),
                info_feeds.FeedsConfig(self.config.path.parent / info_feeds.CONFIG_FILENAME, logger=log),
                send=self._send_info_message,
                validate=lambda message_type, fields: accepts(protocol, message_type, fields),
                logger=log,
                parent=self,
            )
        except Exception as error:  # noqa: BLE001 - the feeds are optional
            log(f"Info feeds: could not be set up: {error!r}")
            return None

    # -- public ---------------------------------------------------------

    def start(self) -> None:
        self.start_spotify()
        self.start_feeds()
        if self.config.pairing is not None:
            self.connect_saved()

    def start_feeds(self) -> None:
        """Read feeds.json (written with defaults the first time). Collects nothing yet."""
        if self.feeds is None:
            return
        try:
            self.feeds.start()
        except Exception as error:  # noqa: BLE001 - the feeds are optional
            log(f"Info feeds: could not start: {error!r}")

    def start_spotify(self) -> None:
        """Open the local Spotify link (127.0.0.1 only). A failure never stops the companion."""
        if self._spotify_started:
            return
        self._spotify_started = True
        try:
            if self.media_config is not None:
                self.media_config.load()  # media.json, written with defaults the first time
                self.mpris.set_poll_seconds(self.media_config.section("music").get("poll_seconds", 1))
            self.mpris.start()
        except Exception as error:  # noqa: BLE001 - optional
            log(f"Music: MPRIS players could not start: {error!r}")
        try:
            self.spotify.start()
        except Exception as error:  # noqa: BLE001 - the pop-up is optional
            log(f"Spotify link: could not start: {error!r}")

    def start_pairing(self, address: str, code: str) -> None:
        code = code.strip()
        if not 1 <= len(code) <= 16 or not all(char.isascii() and (char.isalnum() or char == "-") for char in code):
            self._status("Enter the pairing code shown on the display.")
            return
        try:
            endpoint = resolve_display_address(address)
        except ProtocolError as error:
            self._status(str(error))
            return
        self._stop()
        self._endpoint = endpoint
        self._pairing_code = code
        self._pairing_name = bound((socket.gethostname() or "Linux computer") + " (Linux)", 96)
        self._pairing_client_id = self.config.ensure_client_id()
        self._shown_display_error = False
        self._intentional = False
        self._pending_fingerprint = ""
        self._set_state("pairing")
        self._status("Connecting to the display…")
        self._connect(endpoint.socket_url, fingerprint=None)
        self._pairing_timer.start()

    def connect_saved(self) -> None:
        pairing = self.config.pairing
        if pairing is None:
            self._set_state("idle")
            return
        try:
            endpoint = resolve_display_address(pairing.address)
        except ProtocolError as error:
            self._status(str(error))
            self._schedule_reconnect()
            return
        self._stop()
        self._endpoint = endpoint
        self._intentional = False
        self._auth_retry = False
        self._set_state("connecting")
        self._status("Connecting to the display…")
        self._connect(endpoint.socket_url, fingerprint=pairing.fingerprint)

    def forget_display(self) -> None:
        # Ask the display to drop this computer's credential as well. The
        # short delay lets the frame flush before the socket closes.
        if self.state == "connected" and self.connection is not None and \
                self._send({}, "pair.reset", "connected"):
            self._intentional = True
            QTimer.singleShot(150, self._finish_forget)
            return
        self._finish_forget()

    def _finish_forget(self) -> None:
        self._stop()
        self.config.clear_pairing()
        self._set_state("idle")
        self._status("Display pairing removed.")
        self.pairingChanged.emit()
        self.connectedChanged.emit(False)

    def open_pairing_page(self, address: str | None = None) -> None:
        target = address or (self.config.pairing.address if self.config.pairing else "")
        if not target:
            self._status("Enter the display address first.")
            return
        try:
            endpoint = resolve_display_address(target)
        except ProtocolError as error:
            self._status(str(error))
            return
        QDesktopServices.openUrl(QUrl(endpoint.pairing_url))

    def fetch_pairing_code(self, address: str) -> None:
        """Ask the display's web page for the current pairing code.

        Reading ``/companion/pairing`` starts a pairing window when the display
        is unpaired, exactly like opening the Companion settings page.
        """
        try:
            endpoint = resolve_display_address(address)
        except ProtocolError as error:
            self._status(str(error))
            return
        request = QNetworkRequest(QUrl(endpoint.pairing_status_url))
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, "EspDesktopLinuxCompanion/0.1")
        reply = self._network.get(request)
        timeout = QTimer(reply)
        timeout.setSingleShot(True)
        timeout.timeout.connect(reply.abort)
        timeout.start(6000)
        reply.finished.connect(lambda: self._pairing_code_reply(reply))

    def _pairing_code_reply(self, reply: QNetworkReply) -> None:
        try:
            if reply.error() != QNetworkReply.NetworkError.NoError:
                self._status("Could not read the pairing code from the display.")
                return
            try:
                state = json.loads(bytes(reply.readAll()).decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                self._status("The display returned an invalid pairing response.")
                return
            if state.get("paired") is True:
                self._status("The display is already paired. Reset its Companion pairing first.")
                return
            code = state.get("pairing_code")
            if isinstance(code, str) and code:
                self._status(f"Pairing code: {code}")
                self.pairingCodeFetched.emit(code)
            else:
                self._status("The display did not offer a pairing code.")
        finally:
            reply.deleteLater()

    def fetch_ha_entities(self, url: str, token: str) -> None:
        """Load action-capable Home Assistant entities with the saved token."""
        try:
            base = validate_ha_url(url)
            if not token.strip():
                raise HomeAssistantError("Enter a Home Assistant long-lived access token.")
        except HomeAssistantError as error:
            self.haEntitiesFetched.emit([], str(error))
            return
        request = QNetworkRequest(QUrl(base + "/api/states"))
        request.setRawHeader(b"Authorization", f"Bearer {token.strip()}".encode("utf-8"))
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, "EspDesktopLinuxCompanion/0.1")
        reply = self._network.get(request)
        timeout = QTimer(reply)
        timeout.setSingleShot(True)
        timeout.timeout.connect(reply.abort)
        timeout.start(8000)
        reply.finished.connect(lambda: self._ha_entities_reply(reply))

    def _ha_entities_reply(self, reply: QNetworkReply) -> None:
        try:
            if reply.error() != QNetworkReply.NetworkError.NoError:
                message = "Could not reach Home Assistant. Check the address and token."
                if reply.error() in (
                    QNetworkReply.NetworkError.AuthenticationRequiredError,
                    QNetworkReply.NetworkError.ContentAccessDenied,
                ):
                    message = "Home Assistant rejected the access token."
                self.haEntitiesFetched.emit([], message)
                return
            try:
                states = json.loads(bytes(reply.readAll()).decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                self.haEntitiesFetched.emit([], "Home Assistant returned an invalid response.")
                return
            if not isinstance(states, list):
                self.haEntitiesFetched.emit([], "Home Assistant returned an invalid entity list.")
                return
            entities = [
                entity
                for state in states
                if isinstance(state, dict) and (entity := HAEntity.from_state(state)) is not None
            ]
            entities.sort(key=lambda entity: (entity.label.casefold(), entity.entity_id))
            self.haEntitiesFetched.emit([entity.as_dict() for entity in entities], "")
        finally:
            reply.deleteLater()

    def setup_home_assistant(self) -> None:
        """Enable the display's native ESPHome button API, or start legacy pairing."""
        pairing = self.config.pairing
        if pairing is None:
            self.haSetupFinished.emit("", "", "Pair the display first.")
            return
        try:
            endpoint = resolve_display_address(pairing.address)
        except ProtocolError as error:
            self.haSetupFinished.emit("", "", str(error))
            return
        origin = f"http://{endpoint.host}"
        request = QNetworkRequest(QUrl(origin + "/api/v1/reset"))
        request.setRawHeader(b"Origin", origin.encode("utf-8"))
        request.setRawHeader(b"Sec-Fetch-Site", b"same-origin")
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, "EspDesktopLinuxCompanion/0.1")
        reply = self._network.get(request)
        timeout = QTimer(reply)
        timeout.setSingleShot(True)
        timeout.timeout.connect(reply.abort)
        timeout.start(8000)
        reply.finished.connect(lambda: self._ha_epoch_reply(reply, origin))

    def _ha_epoch_reply(self, reply: QNetworkReply, origin: str) -> None:
        epoch: int | None = None
        try:
            if reply.error() == QNetworkReply.NetworkError.NoError:
                try:
                    state = json.loads(bytes(reply.readAll()).decode("utf-8"))
                    value = state.get("epoch")
                    if isinstance(value, int) and not isinstance(value, bool) and 0 <= value <= 0xFFFFFFFF:
                        epoch = value
                except (UnicodeDecodeError, json.JSONDecodeError, AttributeError):
                    epoch = None
        finally:
            reply.deleteLater()
        self._request_ha_setup_status(origin, epoch)

    def _request_ha_setup_status(self, origin: str, epoch: int | None) -> None:
        request = QNetworkRequest(QUrl(origin + "/api/v1/home-assistant"))
        request.setRawHeader(b"Origin", origin.encode("utf-8"))
        request.setRawHeader(b"Sec-Fetch-Site", b"same-origin")
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, "EspDesktopLinuxCompanion/0.1")
        reply = self._network.get(request)
        timeout = QTimer(reply)
        timeout.setSingleShot(True)
        timeout.timeout.connect(reply.abort)
        timeout.start(8000)
        reply.finished.connect(lambda: self._ha_setup_status_reply(reply, origin, epoch))

    def _ha_setup_status_reply(self, reply: QNetworkReply, origin: str, epoch: int | None) -> None:
        try:
            if reply.error() != QNetworkReply.NetworkError.NoError:
                self.haSetupFinished.emit(
                    "",
                    "",
                    f"Could not read the display's HA setup. Open {origin} in a browser and use "
                    "System → Connectors → Home Assistant.",
                )
                return
            try:
                state = json.loads(bytes(reply.readAll()).decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                self.haSetupFinished.emit("", "", "The display returned an invalid HA setup response.")
                return
            fingerprint = state.get("id")
            if not isinstance(fingerprint, str) or not fingerprint:
                self.haSetupFinished.emit("", "", "The display did not return its HA fingerprint.")
                return
            if "enabled" in state:
                if state.get("enabled") is True:
                    self.haSetupFinished.emit(fingerprint, "esphome-enabled", "")
                    return
                self._ha_setup_post(origin, fingerprint, "enable-esphome", "esphome", epoch)
            elif "paired" in state:
                if state.get("paired") is True:
                    self.haSetupFinished.emit(fingerprint, "legacy-paired", "")
                    return
                self._ha_setup_post(origin, fingerprint, "pair", "legacy", epoch)
            else:
                self.haSetupFinished.emit("", "", "The display did not report a supported HA connector.")
        finally:
            reply.deleteLater()

    def _ha_setup_post(
        self, origin: str, fingerprint: str, operation: str, mode: str, epoch: int | None
    ) -> None:
        request = QNetworkRequest(QUrl(origin + "/api/v1/home-assistant"))
        request.setRawHeader(b"X-EspDesktop-Request", operation.encode("ascii"))
        request.setRawHeader(b"Origin", origin.encode("utf-8"))
        request.setRawHeader(b"Sec-Fetch-Site", b"same-origin")
        if epoch is not None:
            request.setRawHeader(b"X-EspDesktop-Epoch", str(epoch).encode("ascii"))
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, "EspDesktopLinuxCompanion/0.1")
        reply = self._network.post(request, b"")
        timeout = QTimer(reply)
        timeout.setSingleShot(True)
        timeout.timeout.connect(reply.abort)
        timeout.start(8000)
        reply.finished.connect(lambda: self._ha_setup_post_reply(reply, fingerprint, mode))

    def _ha_setup_post_reply(self, reply: QNetworkReply, fingerprint: str, mode: str) -> None:
        try:
            if reply.error() != QNetworkReply.NetworkError.NoError:
                self.haSetupFinished.emit(
                    "",
                    "",
                    "The display rejected the Home Assistant setup request. Open its web editor "
                    "and use System → Connectors → Home Assistant.",
                )
                return
            self.haSetupFinished.emit(fingerprint, mode, "")
        finally:
            reply.deleteLater()

    def open_display_editor(self) -> None:
        target = self.config.pairing.address if self.config.pairing else ""
        if not target:
            self._status("Pair a display first.")
            return
        try:
            endpoint = resolve_display_address(target)
        except ProtocolError as error:
            self._status(str(error))
            return
        QDesktopServices.openUrl(QUrl(endpoint.editor_url))

    def refresh_catalogue(self) -> None:
        self.catalogue.refresh()
        self.presets.bump()
        self._catalogue_time = time.monotonic()
        if self.state == "connected":
            self._send_catalogue()
            self._send_definitions()

    def shutdown(self) -> None:
        self._stop()
        if self._spotify_started:
            self._spotify_started = False
            try:
                self.spotify.stop()
            except Exception as error:  # noqa: BLE001 - quitting must not fail
                log(f"Spotify link: could not stop: {error!r}")
            try:
                self.mpris.stop()
            except Exception as error:  # noqa: BLE001 - quitting must not fail
                log(f"Music: could not stop the MPRIS reader: {error!r}")
        if self.feeds is not None:
            try:
                self.feeds.shutdown()
            except Exception as error:  # noqa: BLE001 - quitting must not fail
                log(f"Info feeds: could not stop: {error!r}")
        self.background.shutdown()
        self.keyboard.shutdown()

    def keyboard_shortcuts_enabled(self) -> bool:
        return self.config.shortcuts_enabled and self._shortcuts_available

    def _refresh_shortcuts_available(self) -> bool:
        """Re-check ydotool and re-advertise keyboard support when it changed. True if it changed."""
        available = shortcuts.available()
        if available == self._shortcuts_available:
            return False
        self._shortcuts_available = available
        log("ydotool is " + ("now available" if available else "no longer available"))
        if self.config.shortcuts_enabled:
            self.presets.bump()
            if self.state == "connected":
                self._send_capabilities()
                self._send_definitions()
        return True

    def set_keyboard_shortcuts(self, enabled: bool) -> None:
        self.config.shortcuts_enabled = enabled
        self.config.save()
        self._shortcuts_available = shortcuts.available()
        self.presets.bump()
        if self.state == "connected":
            self._send_capabilities()
            self._send_definitions()

    # -- transport ------------------------------------------------------

    def _connect(self, url: str, fingerprint: str | None) -> None:
        self._connection_generation += 1
        generation = self._connection_generation
        try:
            connection = WebSocketConnection(
                url,
                lambda event: self._bridge.event.emit((generation, event)),
                fingerprint=fingerprint,
            )
        except WebSocketError as error:
            self._status(str(error))
            self._schedule_reconnect()
            return
        self.connection = connection
        connection.start()

    def _stop(self) -> None:
        self._intentional = True
        # Ignore queued events from the socket we are closing.
        self._connection_generation += 1
        self._pairing_timer.stop()
        self._reconnect_timer.stop()
        self._lock_timer.stop()
        self._timezone_timer.stop()
        self._stop_live_updates()
        self._end_display_session()
        if self.connection is not None:
            self.connection.close()
            self.connection.join(1.0)
            self.connection = None

    def _end_display_session(self) -> None:
        """The display connection is gone: drop app-icon and album-art transfers."""
        self._icon_timer.stop()
        self._icon_transfer = None
        self._icon_queue.clear()
        try:
            self.now_playing.end_session()
        except Exception as error:  # noqa: BLE001 - the pop-up is optional
            log(f"Spotify pop-up: could not end the session: {error!r}")
        if self.feeds is not None:
            try:
                self.feeds.end_session()
            except Exception as error:  # noqa: BLE001 - the feeds are optional
                log(f"Info feeds: could not end the session: {error!r}")
        self.binary_slot.reset()  # the icon owner is gone too; wake no one

    def _on_event(self, payload: object) -> None:
        if not isinstance(payload, tuple) or len(payload) != 2:
            return
        generation, event = payload
        if generation != self._connection_generation or not isinstance(event, WebSocketEvent):
            return
        if event.kind == "open":
            self._pending_fingerprint = event.fingerprint or ""
            if self.state == "pairing":
                self._send(
                    {
                        "code": self._pairing_code,
                        "name": self._pairing_name,
                        "clientId": self._pairing_client_id,
                    },
                    "pair.request",
                    "pairing",
                )
            elif self.state == "connecting":
                self._begin_auth()
        elif event.kind == "text":
            self._on_text(str(event.data))
        elif event.kind == "error":
            self._on_error(str(event.data))
        elif event.kind == "close":
            self._on_close()

    def _begin_auth(self) -> None:
        pairing = self.config.pairing
        if pairing is None:
            self._set_state("idle")
            return
        if pairing.sequence >= 0xFFFFFFFF:
            self._status("Forget the display and pair it again.")
            self._set_state("idle")
            return
        if not self._pending_fingerprint:
            self._status("The display did not present a certificate.")
            self._schedule_reconnect()
            return
        if self._pending_fingerprint != pairing.fingerprint:
            self._status("The display certificate changed. Forget it and pair again.")
            self._set_state("idle")
            return
        sequence = pairing.sequence + 1
        nonce = new_nonce()
        signature = sign_auth_request(pairing.key, sequence, nonce)
        updated = Pairing(
            address=pairing.address,
            fingerprint=pairing.fingerprint,
            key_hex=pairing.key_hex,
            sequence=sequence,
            display_name=pairing.display_name,
            computer_id=pairing.computer_id,
        )
        self.config.set_pairing(updated)
        self._set_state("authenticating")
        fields = {"sequence": sequence, "nonce": nonce, "signature": signature}
        if pairing.computer_id:
            fields["computerId"] = pairing.computer_id
        self._send(fields, "auth.request", "authenticating")
        self._pairing_timer.start()

    def _on_close(self) -> None:
        if self._intentional:
            return
        if self.state == "pairing":
            self._pairing_timer.stop()
            self._set_state("idle")
            self._status("The display closed the pairing connection.")
            return
        if self.config.pairing is not None:
            self._lock_timer.stop()
            self._timezone_timer.stop()
            self._stop_live_updates()
            self._end_display_session()
            self._set_state("reconnecting")
            self._schedule_reconnect()
        else:
            self._set_state("idle")

    def _on_error(self, message: str) -> None:
        if self.state == "pairing":
            self._pairing_timer.stop()
            self._set_state("idle")
            self._status(message)
            return
        # Keep the display's own reason (wrong code, throttled) visible instead
        # of replacing it with the socket close that follows it.
        if not (self.state == "idle" and self.config.pairing is None and self._shown_display_error):
            self._status(message)
        if self.config.pairing is not None:
            self._stop_live_updates()
            self._end_display_session()
            self._set_state("reconnecting")
            self._schedule_reconnect()

    def _schedule_reconnect(self) -> None:
        if self.config.pairing is None:
            self._set_state("idle")
            return
        if self._reconnect_timer.isActive():
            return
        self._failures += 1
        delay = min(30, 2 ** min(self._failures, 5))
        self._status(f"Display unavailable. Reconnecting in {delay}s…")
        self._reconnect_timer.start(delay * 1000)

    def _pairing_timeout(self) -> None:
        if self.state == "pairing":
            self._stop()
            self._set_state("idle")
            self._status("The display did not answer the pairing request.")
        elif self.state == "authenticating":
            self._stop()
            self._set_state("reconnecting")
            self._schedule_reconnect()

    # -- messages -------------------------------------------------------

    def _send(self, fields: dict, message_type: str, state: str) -> bool:
        try:
            message = self.protocol.message(message_type, **fields)
        except ProtocolError as error:
            self._status(f"Companion refused to send {message_type}: {error}")
            return False
        if not self.protocol.validate(message, "mac_to_panel", state):
            self._status(f"Companion refused to send an invalid {message_type} message.")
            return False
        if not self.protocol.encoded_length_ok(message):
            self._status(f"Companion refused to send an oversized {message_type} message.")
            return False
        if self.connection is None:
            return False
        try:
            self.connection.send_text(json.dumps(message, ensure_ascii=False, separators=(",", ":")))
            return True
        except WebSocketError as error:
            self._status(str(error))
            return False

    def _send_now_playing_message(self, message_type: str, fields: dict) -> bool:
        """now_playing and artwork.* for NowPlayingService; never raises."""
        if self.state != "connected" or not self.now_playing.enabled:
            return False
        try:
            return self._send(fields, message_type, "connected")
        except Exception as error:  # noqa: BLE001 - runs from timers and Qt slots
            self._status(f"Companion refused to send {message_type}: {error}")
            return False

    def _send_artwork_frame(self, frame: bytes) -> bool:
        if self.connection is None or self.state != "connected" or not self.now_playing.enabled:
            return False
        try:
            self.connection.send_binary(frame)
            return True
        except Exception as error:  # noqa: BLE001 - never raise into the artwork sender
            self._status(str(error))
            return False

    def _info_feeds_running(self) -> bool:
        """True while the connected display has at least one info feed running; never raises."""
        try:
            return self.feeds is not None and bool(self.feeds.active)
        except Exception:  # noqa: BLE001 - runs inside the message handler
            return False

    def _send_info_message(self, message_type: str, fields: dict) -> bool:
        """info.<kind> for the feed manager, only for a kind this display asked for; never raises."""
        if self.state != "connected" or self.connection is None or self.feeds is None:
            return False
        try:
            if not self.feeds.sends(message_type):
                return False
            return self._send(fields, message_type, "connected")
        except Exception as error:  # noqa: BLE001 - runs from timers and Qt slots
            log(f"Info feeds: could not send {message_type}: {error!r}")
            return False

    def _on_text(self, text: str) -> None:
        try:
            message = json.loads(text)
        except json.JSONDecodeError:
            return
        if not self.protocol.validate(message, "panel_to_mac", self.state):
            return
        message_type = message.get("type")
        if message_type == "hello":
            return
        if message_type == "error":
            self._handle_error(message)
            return
        if self.state == "pairing":
            if message_type == "pair.accepted":
                self._pairing_accepted(message)
            return
        if self.state == "authenticating":
            if message_type == "auth.accepted":
                self._authenticated(message)
            return
        if self.state != "connected":
            return
        if self.now_playing.handle_panel_message(message):
            return  # artwork.ack / artwork.abort / artwork.request
        if message_type == "catalogue.request":
            if time.monotonic() - self._catalogue_time > 60:
                self.catalogue.refresh()
                self._catalogue_time = time.monotonic()
            self._send_catalogue(force=True)
            self._send_definitions()
        elif message_type == "action.invoke":
            self._handle_action(message)
        elif message_type == "value.set":
            self._handle_value_set(message)
        elif message_type == "app_icon.request":
            self._request_icon(str(message.get("appId", "")), message.get("sha256"))
        elif message_type == "app_icon.ack":
            self._icon_ack(message)
        elif message_type == "app_icon.abort":
            self._icon_abort(message)
        elif message_type == "shortcut.catalogue.request":
            self._send_shortcut_page(message)
        elif message_type == "pair.reset":
            self._stop()
            self.config.clear_pairing()
            self._set_state("idle")
            self._status("The display reset its Companion pairing.")
            self.pairingChanged.emit()
            self.connectedChanged.emit(False)

    def _handle_error(self, message: dict) -> None:
        code = str(message.get("code", ""))
        if self.state == "authenticating" and code == "authentication_sequence" and not self._auth_retry:
            last_sequence = message.get("lastSequence")
            pairing = self.config.pairing
            if pairing is not None and isinstance(last_sequence, int):
                self._auth_retry = True
                self.config.set_pairing(
                    Pairing(
                        address=pairing.address,
                        fingerprint=pairing.fingerprint,
                        key_hex=pairing.key_hex,
                        sequence=last_sequence,
                        display_name=pairing.display_name,
                        computer_id=pairing.computer_id,
                    )
                )
                self._stop()
                self._set_state("reconnecting")
                self.connect_saved()
                return
        self._shown_display_error = True
        log(f"display reported error {code or '(none)'} in state {self.state}")
        if code in PAIRING_ERRORS:
            self._status(PAIRING_ERRORS[code])
        else:
            self._status(f"The display reported {code or 'an error'}.")

    def _pairing_accepted(self, message: dict) -> None:
        self._pairing_timer.stop()
        endpoint = self._endpoint
        fingerprint = self._pending_fingerprint
        if endpoint is None or not fingerprint:
            self._status("The display did not complete pairing.")
            self._set_state("idle")
            return
        credential = str(message.get("credential", ""))
        computer_id = message.get("computerId")
        if not isinstance(computer_id, str) or not is_hex16(computer_id):
            computer_id = None
        try:
            pairing = Pairing(
                address=endpoint.address,
                fingerprint=fingerprint,
                key_hex=credential,
                sequence=0,
                display_name=None,
                computer_id=computer_id.lower() if computer_id else None,
            )
            if not pairing.key_hex or len(pairing.key_hex) != 64:
                raise ValueError("invalid credential")
            bytes.fromhex(pairing.key_hex)
        except ValueError:
            self._status("The display returned an invalid pairing credential.")
            self._set_state("idle")
            return
        self._intentional = True
        if self.connection is not None:
            self.connection.close()
            self.connection.join(1.0)
            self.connection = None
        self.config.set_pairing(pairing)
        self.pairingChanged.emit()
        self._status("Paired. Connecting…")
        self.notification.emit("EspDesktop", "The display is paired. Connecting now.")
        QTimer.singleShot(250, self.connect_saved)

    def _authenticated(self, message: dict) -> None:
        self._pairing_timer.stop()
        self.capability_version = int(message.get("capabilityVersion", 0))
        pairing = self.config.pairing
        assigned = message.get("computerId")
        if (
            pairing is not None
            and isinstance(assigned, str)
            and is_hex16(assigned)
            and pairing.computer_id != assigned.lower()
        ):
            self.config.set_pairing(
                Pairing(
                    address=pairing.address,
                    fingerprint=pairing.fingerprint,
                    key_hex=pairing.key_hex,
                    sequence=pairing.sequence,
                    display_name=pairing.display_name,
                    computer_id=assigned.lower(),
                )
            )
        self._failures = 0
        self._auth_retry = False
        self._set_state("connected")
        self._status("Connected to the display.")
        self.connectedChanged.emit(True)
        self.notification.emit("EspDesktop", "Connected to the display.")
        self._timezone = timezone_identifier()
        self._focus_ids = []  # the empty focus below starts every connection
        self._poll_lock(force=True)
        # ydotoold may have started (or stopped) since the last connection.
        self._shortcuts_available = shortcuts.available()
        self._send_capabilities()
        self._send({"actionId": "", "actionIds": []}, "focus.changed", "connected")
        self._send({"identifier": self._timezone}, "timezone.changed", "connected")
        self._catalogue_time = time.monotonic()
        self._send_catalogue(force=True)
        self._send_definitions()
        self._lock_timer.start()
        self._timezone_timer.start()
        self._start_live_updates()
        self._start_now_playing(message)
        self._start_info_feeds(message)

    def _start_info_feeds(self, message: dict) -> None:
        """Info feeds only for the kinds a display lists as "info:<kind>" (custom firmware)."""
        if self.feeds is None or info_feeds is None:
            return
        try:
            wanted = info_feeds.parse_info_features(message)
            running = self.feeds.start_session(wanted)
            if running:
                log(f"Info feeds: on ({', '.join(running)})")
            elif wanted:
                log(f"Info feeds: off (asked for {', '.join(sorted(wanted))}: not available or switched off)")
            else:
                log("Info feeds: off (the display does not ask for any)")
        except Exception as error:  # noqa: BLE001 - the feeds must never drop the session
            log(f"Info feeds: could not start: {error!r}")

    def _start_now_playing(self, message: dict) -> None:
        """Spotify pop-up only for a display that lists "now_playing_popup" (custom firmware)."""
        try:
            features = parse_session_features(message)
            self.now_playing.start_session(
                features.features,
                features.artwork_side,
                self.protocol.maximum_binary_frame_bytes,
            )
            if features.popup:
                log(f"Spotify pop-up: on (artwork {self.now_playing.artwork_side}px)")
            else:
                log("Spotify pop-up: off (the display does not offer now_playing_popup)")
        except Exception as error:  # noqa: BLE001 - the pop-up must never drop the session
            log(f"Spotify pop-up: could not start: {error!r}")

    def _send_capabilities(self) -> None:
        values = capabilities_for(self.capability_version, self.keyboard_shortcuts_enabled())
        self._send({"values": values}, "capabilities", "connected")
        log(f"connected (display capability {self.capability_version}); capabilities: {', '.join(values)}")

    def _send_catalogue(self, force: bool = False) -> bool:
        """Sends the catalogue; unless `force`, only when it differs from the last one sent this session.

        The display refreshes every card for a new catalogue, so an identical resend (a microphone list
        or app refresh that changed nothing) is skipped. Returns True when it was sent.
        """
        try:
            items = self.catalogue.items()
        except Exception:  # noqa: BLE001 - catalogue failures must not drop the session
            items = []
        items = items + media.catalogue_items()
        if self.capability_version >= audio.INPUT_LEVEL_VERSION:
            items = items + list(self._audio_inputs)
        try:
            digest = json.dumps(items, sort_keys=True, separators=(",", ":"), default=str)
        except (TypeError, ValueError):
            digest = None
        if not force and digest is not None and digest == self._catalogue_sent:
            return False
        self._catalogue_sent = digest
        pages = [items[index:index + 48] for index in range(0, len(items), 48)] or [[]]
        self._catalogue_generation = (self._catalogue_generation % 0xFFFFFFFF) + 1
        generation = self._catalogue_generation
        for index, page in enumerate(pages):
            self._send(
                {
                    "generation": generation,
                    "page": index,
                    "complete": index == len(pages) - 1,
                    "items": page,
                },
                "catalogue.page",
                "connected",
            )
        return True

    def _shortcut_apps(self):
        # Presets replay only once their app is confirmed in front, which needs
        # Hyprland; other desktops would refuse every one, so none are offered.
        if not self.keyboard_shortcuts_enabled() or not hyprland.running():
            return []
        return self.catalogue.approved_apps()

    def _send_definitions(self) -> None:
        # Displays from capability 23 ask for presets page by page instead.
        if not DEFINITIONS_VERSION <= self.capability_version < ON_DEMAND_SHORTCUTS_VERSION:
            return
        try:
            definitions = [item for item in self.presets.definitions(self._shortcut_apps())
                           if len(item.encode("utf-8")) <= 7000]
        except Exception as error:  # noqa: BLE001 - presets are optional
            log(f"shortcut presets failed: {error!r}")
            definitions = []
        self._definition_generation = (self._definition_generation % 0xFFFFFFFF) + 1
        pages = definitions or [None]
        for index, definition in enumerate(pages):
            self._send(
                {
                    "generation": self._definition_generation,
                    "page": index,
                    "complete": index == len(pages) - 1,
                    "items": [] if definition is None else [{"kind": "application", "json": definition}],
                },
                "catalogue.definitions.page",
                "connected",
            )

    def _send_shortcut_page(self, message: dict) -> None:
        if self.capability_version < ON_DEMAND_SHORTCUTS_VERSION:
            return
        app_id = str(message.get("appId", ""))
        page = message.get("page")
        try:
            text, complete = self.presets.page(self._shortcut_apps(), app_id, int(page))
        except Exception as error:  # noqa: BLE001 - a bad preset must not drop the session
            log(f"shortcut catalogue page failed: {error!r}")
            text, complete = None, True
        fields = {
            "requestId": message.get("requestId"),
            "appId": app_id,
            "page": page,
            "catalogueVersion": self.presets.revision,
            "complete": complete,
        }
        if text is not None:
            fields["json"] = text
        if not self._send(fields, "shortcut.catalogue.page", "connected") and text is not None:
            fields.pop("json")
            fields["complete"] = True
            self._send(fields, "shortcut.catalogue.page", "connected")

    def _handle_action(self, message: dict) -> None:
        request_id = str(message.get("requestId", ""))
        action_id = str(message.get("actionId", "")) if message.get("kind") == "action" else ""
        session = self._session

        def finish(result: object) -> None:
            status, detail = result if isinstance(result, tuple) else ("failed", "The action failed.")
            if detail:
                self._status(detail)
            if session == self._session and self.state == "connected" and request_id:
                self._send({"requestId": request_id, "status": status}, "action.result", "connected")

        if action_id.startswith("spotify."):
            # Media controls from the Spotify pop-up work while the PC is locked.
            try:
                self.now_playing.invoke_action(action_id, lambda status, detail: finish((status, detail)))
            except Exception as error:  # noqa: BLE001 - a bad action must not drop the session
                log(f"Spotify pop-up: {action_id} failed: {error!r}")
                finish(("failed", "The Spotify action failed."))
            return
        if action_id.startswith("info.") and self._info_feeds_running():
            # Requests from the info sheets (refresh, month, symbol) only read
            # data, so they work while the PC is locked. Without any info feed
            # running (stock firmware) this branch is never taken.
            try:
                result = self.feeds.handle_action(action_id, self.locked)
            except Exception as error:  # noqa: BLE001 - a bad request must not drop the session
                log(f"Info feeds: {action_id} failed: {error!r}")
                result = ("failed", "")
            finish(result)
            return
        if self.locked and action_id:
            finish(("not_allowed", "The desktop is locked."))
            return
        if action_id == LOCK_ACTION_ID:
            def locked_finish(result: object) -> None:
                finish(result)
                if session == self._session and self.state == "connected":
                    self._poll_lock()  # mirror the new lock on the display straight away

            # On Hyprland locking waits for the compositor to confirm the lock.
            self.background.run(lambda: self.actions.invoke(message, False), locked_finish)
            return
        if action_id.startswith("shortcut."):
            if self.config.shortcuts_enabled and not self._shortcuts_available:
                self._refresh_shortcuts_available()  # ydotoold may have started since the last check
            if not self.keyboard_shortcuts_enabled():
                finish(("not_allowed", "Keyboard shortcuts are turned off in EspDesktop Companion."))
                return
            if not self.lock_known:
                finish(("not_allowed", "Keyboard shortcuts are blocked: the screen lock state cannot be read."))
                return
            requested_app = str(message.get("appId", ""))
            app = self.catalogue.find(requested_app) if requested_app else None

            def still_allowed() -> bool:
                # Asked from the replay worker before every stroke, as on Windows.
                return (lock_state() is False and self.keyboard_shortcuts_enabled()
                        and (not requested_app or self.catalogue.find(requested_app) is not None))

            def replay() -> tuple[str, str]:
                status, detail = shortcuts.perform(action_id, app, bool(requested_app), still_allowed)
                log(f"shortcut {action_id}{' for ' + requested_app if requested_app else ''}: {status}"
                    + (f" ({detail})" if detail and status != "performed" else ""))
                return status, detail

            self.keyboard.run(replay, finish)
            return
        if action_id.startswith(WINDOW_CLOSE_PREFIX):
            # hyprctl runs on a worker. A close does no focus bookkeeping: nothing
            # waits for a window to come to the front, and the next focus poll
            # reports whatever has focus afterwards.
            self.background.run(lambda: self.actions.invoke(message, False), finish)
            return
        if media.is_media_action(action_id):
            def transport() -> tuple[str, str]:
                status, detail = media.perform(action_id)
                log(f"media {action_id}: {status} {detail}".rstrip())
                return status, detail

            self.background.run(transport, finish)
            return
        status, detail = self.actions.invoke(message, self.locked)
        app = self.catalogue.find(action_id) if status == "opened" and action_id else None
        if app is not None and hyprland.running():
            # A launched app counts as activated once its window is in front, so
            # an app preset can send its keys (as on Windows, wait up to 3 s).
            self.background.run(
                lambda: ("activated", detail) if shortcuts.wait_for_active(app, 3.0) else (status, detail),
                finish,
            )
            return
        finish((status, detail))

    # -- volume and microphone --------------------------------------------

    @staticmethod
    def _audio_identifier(targets: list[tuple[str, set[str]]]):
        """Map a playback stream's properties to an approved app id (runs on a worker)."""

        def identify(properties: dict) -> str | None:
            names = set()
            for key in ("application.process.binary", "application.name", "application.id",
                        "pipewire.access.portal.app_id", "application.icon_name"):
                value = properties.get(key)
                if isinstance(value, str) and value.strip():
                    name = value.strip().lower()
                    names.update((name, "-".join(name.split())))
                    if "." in name:
                        names.add(name.rsplit(".", 1)[-1])
            if not names:
                return None
            for app_id, app_targets in targets:
                if names & app_targets:
                    return app_id
            return None

        return identify

    def _start_live_updates(self) -> None:
        self._session += 1
        self._audio_sent.clear()
        self._audio_dirty.clear()
        if self.capability_version >= SYSTEM_METRICS_VERSION and self._metrics.available():
            self._metrics_timer.start()
            self._publish_metrics()
        if audio.available():
            self._audio_monitor.start()
            self._audio_timer.start()
            self._refresh_audio()

    def _stop_live_updates(self) -> None:
        self._metrics_timer.stop()
        self._audio_timer.stop()
        self._audio_monitor.stop()
        self._audio_sent.clear()

    def _audio_tick(self) -> None:
        # pactl subscribe pushes changes; poll slowly as a safety net, faster without it.
        self._audio_ticks += 1
        if not self._audio_monitor.active or self._audio_ticks % 4 == 0:
            self._refresh_audio()

    def _refresh_audio(self) -> None:
        if self.state != "connected":
            return
        if self._audio_busy:
            self._audio_again = True
            return
        self._audio_busy = True
        session = self._session
        identify = self._audio_identifier(
            [(app.id, shortcuts.app_targets(app)) for app in self.catalogue.approved_apps()]
        )

        def done(snapshot: object) -> None:
            self._audio_busy = False
            if session == self._session and self.state == "connected" and isinstance(snapshot, audio.AudioSnapshot):
                self._publish_audio(snapshot)
            if self._audio_again:
                self._audio_again = False
                self._refresh_audio()

        self.background.run(lambda: audio.read_snapshot(identify), done)

    def _publish_audio(self, snapshot: audio.AudioSnapshot) -> None:
        self._audio_snapshot = snapshot
        if snapshot.inputs != self._audio_inputs:
            self._audio_inputs = list(snapshot.inputs)
            if self.capability_version >= audio.INPUT_LEVEL_VERSION:
                self._send_catalogue()
        current = {key: value for key, value in snapshot.values.items()
                   if audio.supported(key, self.capability_version)}
        for control in [key for key in self._audio_sent if key not in current]:
            self._send({"controlId": control, "available": False}, "value.state", "connected")
            self._audio_sent.pop(control, None)
        for control, state in current.items():
            if self._audio_sent.get(control) == state and control not in self._audio_dirty:
                continue
            fields: dict = {"controlId": control, "available": state.value is not None}
            if state.value is not None:
                fields["value"] = state.value
            elif state.no_input_device:
                fields["noInputDevice"] = True
            if self._send(fields, "value.state", "connected"):
                self._audio_sent[control] = state
        self._audio_dirty.clear()

    def _handle_value_set(self, message: dict) -> None:
        request_id = str(message.get("requestId", ""))
        control = str(message.get("controlId", ""))
        value = message.get("value")
        session = self._session
        if self.locked or not self.lock_known or not audio.available() or \
                not audio.supported(control, self.capability_version):
            self._send({"requestId": request_id, "status": "not_allowed"}, "action.result", "connected")
            return
        snapshot = self._audio_snapshot

        def apply() -> bool:
            # The 1 s lock poll may not have seen a lock that just started.
            return lock_state() is False and audio.set_value(control, int(value), snapshot)

        def done(changed: object) -> None:
            if session != self._session or self.state != "connected":
                return
            self._send({"requestId": request_id, "status": "performed" if changed else "not_allowed"},
                       "action.result", "connected")
            if changed:
                # Confirm the new value even if it equals the last one we sent.
                self._audio_dirty.add(control)
                self._refresh_audio()
            else:
                log(f"value.set {control}={value} refused")

        self.background.run(apply, done)

    # -- PC stats -------------------------------------------------------------

    def _publish_metrics(self) -> None:
        if self.state != "connected" or self._metrics_busy:
            return
        self._metrics_busy = True
        session = self._session

        def done(fields: object) -> None:
            self._metrics_busy = False
            if session != self._session or self.state != "connected" or not isinstance(fields, dict):
                return
            self._metrics_generation = (self._metrics_generation % 0xFFFFFFFF) + 1
            first = self._metrics_generation == 1
            if not self._send({"generation": self._metrics_generation, **fields}, "system_metrics", "connected"):
                log("system_metrics refused by the contract check")
            elif first:
                log(f"sending PC stats every {METRICS_INTERVAL_MS // 1000} s")

        self.background.run(self._metrics.sample, done)

    # -- timers ---------------------------------------------------------

    def _tick(self) -> None:
        self._poll_lock()
        self._poll_focus()
        self._ticks += 1
        if self._ticks % 5 == 0:
            self._refresh_shortcuts_available()

    def _poll_lock(self, force: bool = False) -> None:
        state = lock_state()
        known = state is not None
        if not known and not self._lock_unreadable_logged:
            log("cannot read the screen lock state; keyboard shortcuts and volume changes are blocked")
            self._lock_unreadable_logged = True
        elif known and self._lock_unreadable_logged:
            log("the screen lock state is readable again")
            self._lock_unreadable_logged = False
        self.lock_known = known
        # An unreadable state keeps the last known one, so a single failed query
        # while locked does not tell the display it is unlocked.
        locked = self.locked if state is None else state is True
        if force or locked != self.locked:
            self.locked = locked
            self._send({"locked": locked}, "session.lock", "connected")
            if locked:
                self._icon_queue.clear()
                self._icon_transfer = None
                self._icon_timer.stop()
                self.binary_slot.release(BinaryTransferSlot.ICON)
                self._publish_focus([])

    def _poll_focus(self) -> None:
        """Report the approved app in front (Hyprland), so the display can send its shortcuts directly."""
        if self.state != "connected" or self._focus_busy or not hyprland.running():
            return
        self._focus_busy = True
        session = self._session
        # The display rejects a whole focus.changed whose ids are not printable
        # ASCII without "|" or ","; such apps are not on its cards anyway.
        targets = [(app.id, shortcuts.app_targets(app)) for app in self.catalogue.approved_apps()
                   if app.id.isascii() and app.id.isprintable() and not set(app.id) & {"|", ","}]

        def done(ids: object) -> None:
            self._focus_busy = False
            if session == self._session and self.state == "connected" and isinstance(ids, list):
                self._publish_focus(ids)

        self.background.run(lambda: shortcuts.focused_app_ids(targets), done)

    def _publish_focus(self, ids: list[str]) -> None:
        if self.locked or not self.lock_known:
            ids = []  # never offer an app's shortcuts over the lock screen
        if ids == self._focus_ids:
            return
        if self._send({"actionId": ids[0] if ids else "", "actionIds": ids}, "focus.changed", "connected"):
            self._focus_ids = list(ids)

    def _poll_timezone(self) -> None:
        value = timezone_identifier()
        if value != self._timezone:
            self._timezone = value
            self._send({"identifier": value}, "timezone.changed", "connected")

    # -- app icons ------------------------------------------------------

    def _request_icon(self, app_id: str, requested_sha: object) -> None:
        app = self.catalogue.find(app_id)
        media_kind = media.icon_kind(app_id) if app is None and media.available() else None
        if app is None and media_kind is None:
            self._send({"appId": app_id}, "app_icon.unavailable", "connected")
            return
        side = self.protocol.app_icon_side if self.capability_version >= 5 else self.protocol.app_icon_legacy_side
        try:
            pixels = app_icon_rgb565a8(app, side) if app is not None else media_icon_rgb565a8(media_kind, side)
        except Exception:  # noqa: BLE001 - a bad icon must not break the session
            pixels = None
        if not pixels:
            self._send({"appId": app_id}, "app_icon.unavailable", "connected")
            return
        digest = sha256_hex(pixels)
        if isinstance(requested_sha, str) and requested_sha.lower() == digest:
            self._send({"appId": app_id, "sha256": digest}, "app_icon.unchanged", "connected")
            return
        if self._icon_transfer is not None and self._icon_transfer["app_id"] == app_id:
            return
        if any(item[0] == app_id for item in self._icon_queue):
            return
        self._icon_queue.append((app_id, pixels, digest))
        self._next_icon()

    def _next_icon(self) -> None:
        if self._icon_transfer is not None:
            return
        if not self._icon_queue:
            # No icon left: hand the binary slot to waiting album art.
            self.binary_slot.release(BinaryTransferSlot.ICON)
            return
        # App icons go first: park in-flight album art (artwork.abort), then take the slot.
        self.now_playing.artwork.yield_to_icons()
        if not self.binary_slot.try_acquire(BinaryTransferSlot.ICON):
            return  # stays queued; the slot wakes this when it frees up
        while self._icon_queue:
            app_id, pixels, digest = self._icon_queue.pop(0)
            self._icon_generation = (self._icon_generation % 0xFFFFFFFF) + 1
            generation = self._icon_generation
            self._icon_transfer = {
                "app_id": app_id,
                "pixels": pixels,
                "sha256": digest,
                "generation": generation,
                "offset": 0,
            }
            sent = self._send(
                {
                    "appId": app_id,
                    "generation": generation,
                    "byteLength": len(pixels),
                    "sha256": digest,
                    "format": "rgb565a8",
                },
                "app_icon.begin",
                "connected",
            )
            if not sent:
                self._icon_transfer = None
                continue
            self._icon_timer.start()
            return
        self.binary_slot.release(BinaryTransferSlot.ICON)

    def _icon_ack(self, message: dict) -> None:
        transfer = self._icon_transfer
        if transfer is None:
            return
        if message.get("generation") != transfer["generation"]:
            return
        if message.get("nextOffset") != transfer["offset"]:
            return
        if self.connection is None:
            return
        pixels = transfer["pixels"]
        offset = transfer["offset"]
        if offset >= len(pixels):
            return
        chunk = pixels[offset:offset + APP_ICON_CHUNK_BYTES]
        frame = (
            b"ICON"
            + transfer["generation"].to_bytes(4, "big")
            + offset.to_bytes(4, "big")
            + chunk
        )
        self.connection.send_binary(frame)
        transfer["offset"] = offset + len(chunk)
        self._icon_timer.start()
        if transfer["offset"] >= len(pixels):
            self._send(
                {"appId": transfer["app_id"], "generation": transfer["generation"]},
                "app_icon.end",
                "connected",
            )
            self._icon_transfer = None
            self._icon_timer.stop()
            self._next_icon()

    def _icon_abort(self, message: dict) -> None:
        transfer = self._icon_transfer
        if transfer is None:
            return
        if (
            message.get("appId") == transfer["app_id"]
            and message.get("generation") == transfer["generation"]
        ):
            self._icon_transfer = None
            self._icon_timer.stop()
            self._next_icon()

    def _icon_timeout(self) -> None:
        transfer = self._icon_transfer
        if transfer is None:
            return
        self._send(
            {"appId": transfer["app_id"], "generation": transfer["generation"]},
            "app_icon.abort",
            "connected",
        )
        self._icon_transfer = None
        self._next_icon()

    # -- state ----------------------------------------------------------

    def _set_state(self, state: str) -> None:
        if state != self.state:
            self.state = state
            self.stateChanged.emit(state)

    def _status(self, message: str) -> None:
        self.statusChanged.emit(message)
