#!/usr/bin/env python3
"""Loads a .clap bundle through the operating system's loader and walks its entry the way a host
does: clap_entry -> init -> the plugin factory -> descriptor(s). Prints the descriptors and exits
0 when the bundle exposes at least one; a smoke test that needs no host and no validator.

Usage: clap_probe.py <bundle.clap>   (Windows and Linux; macOS bundles once M11 packages them)
"""
import ctypes
import os
import sys


class ClapVersion(ctypes.Structure):
    _fields_ = [("major", ctypes.c_uint32), ("minor", ctypes.c_uint32), ("revision", ctypes.c_uint32)]


INIT = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_char_p)
DEINIT = ctypes.CFUNCTYPE(None)
GET_FACTORY = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_char_p)


class ClapEntry(ctypes.Structure):
    _fields_ = [("clap_version", ClapVersion), ("init", INIT), ("deinit", DEINIT), ("get_factory", GET_FACTORY)]


class ClapDescriptor(ctypes.Structure):
    _fields_ = [
        ("clap_version", ClapVersion),
        ("id", ctypes.c_char_p),
        ("name", ctypes.c_char_p),
        ("vendor", ctypes.c_char_p),
        ("url", ctypes.c_char_p),
        ("manual_url", ctypes.c_char_p),
        ("support_url", ctypes.c_char_p),
        ("version", ctypes.c_char_p),
        ("description", ctypes.c_char_p),
        ("features", ctypes.POINTER(ctypes.c_char_p)),
    ]


GET_COUNT = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.c_void_p)
GET_DESCRIPTOR = ctypes.CFUNCTYPE(ctypes.POINTER(ClapDescriptor), ctypes.c_void_p, ctypes.c_uint32)
CREATE_PLUGIN = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p)


class ClapFactory(ctypes.Structure):
    _fields_ = [("get_plugin_count", GET_COUNT), ("get_plugin_descriptor", GET_DESCRIPTOR), ("create_plugin", CREATE_PLUGIN)]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 1
    path = os.path.abspath(sys.argv[1])
    if not os.path.exists(path):
        print(f"clap_probe: not found: {path}", file=sys.stderr)
        return 2
    library = ctypes.CDLL(path)
    entry = ClapEntry.in_dll(library, "clap_entry")
    v = entry.clap_version
    print(f"clap_entry: CLAP {v.major}.{v.minor}.{v.revision}")
    if not entry.init(path.encode("utf-8")):
        print("clap_probe: init failed", file=sys.stderr)
        return 3
    factory_address = entry.get_factory(b"clap.plugin-factory")
    if not factory_address:
        print("clap_probe: no plugin factory", file=sys.stderr)
        entry.deinit()
        return 3
    factory = ClapFactory.from_address(factory_address)
    count = factory.get_plugin_count(factory_address)
    print(f"plugins: {count}")
    for index in range(count):
        descriptor = factory.get_plugin_descriptor(factory_address, index).contents
        features = []
        i = 0
        while descriptor.features and descriptor.features[i]:
            features.append(descriptor.features[i].decode("utf-8"))
            i += 1
        print(f"  [{index}] id={descriptor.id.decode()} name='{descriptor.name.decode()}' vendor='{descriptor.vendor.decode()}' "
              f"version={descriptor.version.decode()} features={features}")
    entry.deinit()
    return 0 if count > 0 else 3


if __name__ == "__main__":
    sys.exit(main())
