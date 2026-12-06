"""Run blocking helpers (pactl, ydotool, playerctl, psutil) off the Qt thread."""
from __future__ import annotations

import sys
from concurrent.futures import Future, ThreadPoolExecutor
from typing import Any, Callable

from PyQt6.QtCore import QObject, Qt, pyqtSignal


class Background(QObject):
    _finished = pyqtSignal(object)

    def __init__(self, parent: QObject | None = None, workers: int = 4) -> None:
        super().__init__(parent)
        self._pool = ThreadPoolExecutor(max_workers=workers, thread_name_prefix="espdesktop-work")
        self._finished.connect(self._deliver, Qt.ConnectionType.QueuedConnection)

    def run(self, work: Callable[[], Any], done: Callable[[Any], None] | None = None) -> None:
        """Call ``work`` on a worker thread, then ``done(result)`` on the Qt thread.

        ``done`` receives None when ``work`` raised.
        """
        future = self._pool.submit(work)
        future.add_done_callback(lambda finished: self._finished.emit((done, finished)))

    def _deliver(self, payload: object) -> None:
        done, future = payload  # type: ignore[misc]
        assert isinstance(future, Future)
        try:
            result = future.result()
        except Exception as error:  # noqa: BLE001 - a helper failure must not drop the session
            print(f"espdesktop: background task failed: {error!r}", file=sys.stderr, flush=True)
            result = None
        if done is not None:
            try:
                done(result)
            except Exception as error:  # noqa: BLE001 - PyQt aborts on exceptions escaping a slot
                print(f"espdesktop: background result handler failed: {error!r}", file=sys.stderr, flush=True)

    def shutdown(self) -> None:
        self._pool.shutdown(wait=False, cancel_futures=True)
