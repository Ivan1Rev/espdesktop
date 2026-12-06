"""Find the key that types a character on the active keyboard layout (Hyprland).

ydotool sends key codes, and the compositor turns them into characters through
the keyboard layout. A preset's "control+z" has to press the key that types
"z" on the user's layout, which is the US "y" key on a German keyboard. On
Hyprland the ydotoold keyboard's keymap is compiled with libxkbcommon and
searched; elsewhere this module reports that the layout is unknown.
"""
from __future__ import annotations

import ctypes
import ctypes.util
import threading

from . import hyprland

_XKB_KEYCODE_OFFSET = 8  # XKB key code = evdev code + 8
_YDOTOOL_KEYBOARD = "ydotoold-virtual-device"


class _Names(ctypes.Structure):
    _fields_ = [(name, ctypes.c_char_p) for name in ("rules", "model", "layout", "variant", "options")]


_library_lock = threading.Lock()
_library: ctypes.CDLL | None = None
_library_loaded = False
_context: int | None = None


def _xkb() -> ctypes.CDLL | None:
    """libxkbcommon with the prototypes used here, or None when it is missing."""
    global _library, _library_loaded, _context
    with _library_lock:
        if _library_loaded:
            return _library
        _library_loaded = True
        try:
            lib = ctypes.CDLL(ctypes.util.find_library("xkbcommon") or "libxkbcommon.so.0")
            pointer, u32 = ctypes.c_void_p, ctypes.c_uint32
            lib.xkb_context_new.restype = pointer
            lib.xkb_context_new.argtypes = [ctypes.c_int]
            lib.xkb_keymap_new_from_names.restype = pointer
            lib.xkb_keymap_new_from_names.argtypes = [pointer, ctypes.POINTER(_Names), ctypes.c_int]
            for name in ("xkb_keymap_min_keycode", "xkb_keymap_max_keycode", "xkb_keymap_num_layouts"):
                getattr(lib, name).restype = u32
                getattr(lib, name).argtypes = [pointer]
            lib.xkb_keymap_num_layouts_for_key.restype = u32
            lib.xkb_keymap_num_layouts_for_key.argtypes = [pointer, u32]
            lib.xkb_keymap_key_get_syms_by_level.restype = ctypes.c_int
            lib.xkb_keymap_key_get_syms_by_level.argtypes = [pointer, u32, u32, u32, ctypes.POINTER(ctypes.POINTER(u32))]
            lib.xkb_keysym_from_name.restype = u32
            lib.xkb_keysym_from_name.argtypes = [ctypes.c_char_p, ctypes.c_int]
            context = lib.xkb_context_new(0)
        except (OSError, AttributeError):
            return None
        if not context:
            return None
        _library, _context = lib, context
        return lib


class Keymap:
    """A compiled XKB keymap, searched for the keys that type keysyms without Shift or AltGr."""

    def __init__(self, lib: ctypes.CDLL, keymap: int) -> None:
        self._lib = lib
        self._keymap = keymap
        self._symbols: dict[int, dict[int, list[int]]] = {}  # layout -> keysym -> evdev codes
        self._lock = threading.Lock()

    @property
    def layouts(self) -> int:
        return int(self._lib.xkb_keymap_num_layouts(self._keymap))

    def _table(self, layout: int) -> dict[int, list[int]]:
        with self._lock:
            table = self._symbols.get(layout)
            if table is not None:
                return table
            table = {}
            lib, keymap = self._lib, self._keymap
            symbols = ctypes.POINTER(ctypes.c_uint32)()
            for keycode in range(lib.xkb_keymap_min_keycode(keymap), lib.xkb_keymap_max_keycode(keymap) + 1):
                groups = lib.xkb_keymap_num_layouts_for_key(keymap, keycode)
                if not groups:
                    continue
                # Keys with fewer groups wrap, as the compositor's key state does.
                count = lib.xkb_keymap_key_get_syms_by_level(keymap, keycode, layout % groups, 0,
                                                            ctypes.byref(symbols))
                for index in range(max(0, count)):
                    table.setdefault(int(symbols[index]), []).append(keycode - _XKB_KEYCODE_OFFSET)
            self._symbols[layout] = table
            return table

    def code_for(self, keysym_name: str, layout: int, preferred: int | None = None) -> int | None:
        """The evdev code that types ``keysym_name`` at the first level of ``layout``."""
        keysym = self._lib.xkb_keysym_from_name(keysym_name.encode("ascii"), 0)
        if not keysym:
            return None
        codes = self._table(layout).get(int(keysym), [])
        if not codes:
            return None
        return preferred if preferred in codes else min(codes)


_keymaps: dict[tuple[str, ...], Keymap | None] = {}
_keymaps_lock = threading.Lock()


def compile_keymap(rules: str = "", model: str = "", layout: str = "", variant: str = "",
                   options: str = "") -> Keymap | None:
    """Compile (and cache) a keymap from XKB rule names; None when libxkbcommon cannot."""
    key = (rules, model, layout, variant, options)
    with _keymaps_lock:
        if key in _keymaps:
            return _keymaps[key]
        lib = _xkb()
        result: Keymap | None = None
        if lib is not None:
            # Empty names mean "the default", as in the compositor's own configuration.
            names = _Names(*(value.encode("utf-8") or None for value in key))
            keymap = lib.xkb_keymap_new_from_names(_context, ctypes.byref(names), 0)
            result = Keymap(lib, keymap) if keymap else None
        _keymaps[key] = result
        return result


class ActiveLayout:
    """The keyboard layout the ydotoold keyboard currently types with."""

    def __init__(self, layouts: list[str], variants: list[str], index: int, keymap: Keymap | None) -> None:
        self.layouts = layouts
        self.variants = variants
        self.index = index
        self.keymap = keymap

    @property
    def plain_us(self) -> bool:
        """The active layout is US with no variant, so US key positions are right."""
        index = self.index if 0 <= self.index < len(self.layouts) else 0
        layout = self.layouts[index] if self.layouts else "us"
        variant = self.variants[index] if index < len(self.variants) else ""
        return layout in ("us", "") and not variant


def active_layout() -> ActiveLayout | None:
    """The layout ydotool's keys are read with, on Hyprland; None when it cannot be found."""
    if not hyprland.running():
        return None
    devices = hyprland.query("devices", timeout=1.0)
    keyboards = devices.get("keyboards") if isinstance(devices, dict) else None
    if not isinstance(keyboards, list):
        return None
    keyboards = [item for item in keyboards if isinstance(item, dict)]
    keyboard = next((item for item in keyboards if item.get("name") == _YDOTOOL_KEYBOARD), None) or \
        next((item for item in keyboards if item.get("main") is True), None)
    if keyboard is None:
        return None
    names = [str(keyboard.get(field) or "") for field in ("rules", "model", "layout", "variant", "options")]
    index = keyboard.get("active_layout_index", 0)
    index = index if isinstance(index, int) and not isinstance(index, bool) and index >= 0 else 0
    layouts = [item.strip() for item in names[2].split(",")] if names[2] else []
    variants = [item.strip() for item in names[3].split(",")] if names[3] else []
    return ActiveLayout(layouts, variants, index, compile_keymap(*names))
