"""Load an OFX bundle and check its exported identity, without starting Resolve."""
import argparse
import ctypes
from pathlib import Path


class OfxPluginPrefix(ctypes.Structure):
    _fields_ = [
        ("pluginApi", ctypes.c_char_p), ("apiVersion", ctypes.c_int),
        ("pluginIdentifier", ctypes.c_char_p), ("pluginVersionMajor", ctypes.c_uint),
        ("pluginVersionMinor", ctypes.c_uint),
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, default=Path(__file__).resolve().parents[1] /
                        "build/bundle/SpektraLab.ofx.bundle")
    args = parser.parse_args()
    plugin = ctypes.WinDLL(str(args.bundle / "Contents/Win64/SpektraLab.ofx"))
    plugin.OfxGetNumberOfPlugins.argtypes = []
    plugin.OfxGetNumberOfPlugins.restype = ctypes.c_int
    plugin.OfxGetPlugin.argtypes = [ctypes.c_int]
    plugin.OfxGetPlugin.restype = ctypes.POINTER(OfxPluginPrefix)
    count = plugin.OfxGetNumberOfPlugins()
    if count != 1:
        raise RuntimeError(f"unexpected plugin count: {count}")
    item = plugin.OfxGetPlugin(0).contents
    actual = (item.pluginApi, item.apiVersion, item.pluginIdentifier,
              item.pluginVersionMajor, item.pluginVersionMinor)
    expected = (b"OfxImageEffectPluginAPI", 1, b"com.spektralab.ofx.film", 0, 27)
    if actual != expected:
        raise RuntimeError(f"OFX identity/version mismatch: {actual!r}")
    print("OFX load OK: count=1, api=OfxImageEffectPluginAPI v1, "
          f"id=com.spektralab.ofx.film, version={item.pluginVersionMajor}.{item.pluginVersionMinor}")


if __name__ == "__main__":
    main()
