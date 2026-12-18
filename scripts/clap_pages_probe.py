"""Check a built Windows CLAP's static pages against renderer JSON in an isolated process.

Public CLAP 1.2.10 C ABI only, no Keel implementation access. This is a focused bundle probe,
not clap-validator or a DAW acceptance test. Run: python clap_pages_probe.py BUNDLE PARAMS_JSON
"""
from __future__ import annotations

import ctypes as c
import json
from pathlib import Path
import sys


class Version(c.Structure):
    _fields_ = [(field, c.c_uint32) for field in ("major", "minor", "revision")]


class Entry(c.Structure):
    _fields_ = [("version", Version), ("init", c.CFUNCTYPE(c.c_bool, c.c_char_p)),
                ("deinit", c.CFUNCTYPE(None)), ("get_factory", c.CFUNCTYPE(c.c_void_p, c.c_char_p))]


class Host(c.Structure):
    _fields_ = [("version", Version), ("data", c.c_void_p)] + [
        (field, c.c_char_p) for field in ("name", "vendor", "url", "version_text")
    ] + [("get_extension", c.CFUNCTYPE(c.c_void_p, c.c_void_p, c.c_char_p))] + [
        (field, c.CFUNCTYPE(None, c.c_void_p)) for field in ("restart", "process", "callback")]


class Factory(c.Structure):
    _fields_ = [("count", c.CFUNCTYPE(c.c_uint32, c.c_void_p)),
                ("descriptor", c.CFUNCTYPE(c.c_void_p, c.c_void_p, c.c_uint32)),
                ("create", c.CFUNCTYPE(c.c_void_p, c.c_void_p, c.POINTER(Host), c.c_char_p))]


class Plugin(c.Structure):
    _fields_ = [("descriptor", c.c_void_p), ("data", c.c_void_p),
                ("init", c.CFUNCTYPE(c.c_bool, c.c_void_p)),
                ("destroy", c.CFUNCTYPE(None, c.c_void_p))] + [
        (field, c.c_void_p) for field in ("activate", "deactivate", "start", "stop", "reset", "process")
    ] + [("get_extension", c.CFUNCTYPE(c.c_void_p, c.c_void_p, c.c_char_p)), ("main_thread", c.c_void_p)]


class Page(c.Structure):
    _fields_ = [("section", c.c_char * 256), ("id", c.c_uint32), ("name", c.c_char * 256),
                ("parameters", c.c_uint32 * 8), ("preset", c.c_bool)]


class Remote(c.Structure):
    _fields_ = [("count", c.CFUNCTYPE(c.c_uint32, c.c_void_p)),
                ("get", c.CFUNCTYPE(c.c_bool, c.c_void_p, c.c_uint32, c.POINTER(Page)))]


def check(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def param_id(text: str | None) -> int:
    if text is None:
        return 0xFFFFFFFF
    value = 2166136261
    for byte in text.encode("utf-8"):
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def probe(bundle: Path, expected: dict) -> None:
    check(sys.platform == "win32" and c.sizeof(c.c_void_p) == 8, "probe requires 64-bit Windows Python")
    library = c.CDLL(str(bundle.resolve()))
    entry = Entry.in_dll(library, "clap_entry")
    check(entry.init(str(bundle.resolve()).encode("utf-8")), "entry init failed")
    try:
        pointer = entry.get_factory(b"clap.plugin-factory")
        check(bool(pointer), "missing factory")
        factory = c.cast(pointer, c.POINTER(Factory)).contents
        host = Host()
        host.version = Version(1, 2, 10)
        host.name, host.vendor, host.url, host.version_text = b"Keel page probe", b"Keel", b"", b"1"
        # Keep callback objects alive through destroy; no optional host extensions are offered.
        callbacks = [Host._fields_[6][1](lambda *_: None)] + [
            Host._fields_[7][1](lambda *_: None) for _ in range(3)]
        host.get_extension, host.restart, host.process, host.callback = callbacks
        instance = factory.create(pointer, c.byref(host), expected["id"].encode("utf-8"))
        check(bool(instance), "factory rejected product")
        plugin = c.cast(instance, c.POINTER(Plugin)).contents
        try:
            check(plugin.init(instance), "plugin init failed")
            pages = expected["controllerPages"]
            remote_ptr = plugin.get_extension(instance, b"clap.remote-controls/2")
            check(bool(remote_ptr) == bool(pages), "extension presence disagrees with product")
            check(not plugin.get_extension(instance, b"clap.remote-controls.draft/2"), "unexpected draft alias")
            if not pages:
                return
            remote = c.cast(remote_ptr, c.POINTER(Remote)).contents
            check(remote.count(instance) == len(pages), "page count mismatch")
            for index, item in enumerate(pages):
                page = Page()
                check(remote.get(instance, index, c.byref(page)), "page query failed")
                check(page.id == item["id"] and page.name.decode("utf-8") == item["name"]
                      and page.section.decode("utf-8") == item["section"] and not page.preset, "page metadata mismatch")
                check(list(page.parameters) == [param_id(text) for text in item["parameters"]], "slot identity mismatch")
            check(not remote.get(instance, len(pages), c.byref(Page())), "out-of-range page accepted")
            check(not remote.get(instance, 0, None), "null output accepted")
        finally:
            plugin.destroy(instance)
    finally:
        entry.deinit()


if __name__ == "__main__":
    try:
        probe(Path(sys.argv[1]), json.loads(Path(sys.argv[2]).read_text(encoding="utf-8")))
        print("CLAP controller pages match renderer metadata")
    except (RuntimeError, OSError, ValueError, KeyError, IndexError) as error:
        print(f"CLAP controller probe: {error}", file=sys.stderr)
        sys.exit(1)
