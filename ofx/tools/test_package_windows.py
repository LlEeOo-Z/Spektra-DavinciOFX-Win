"""Release guard tests. No real binary is loaded and no system folder is touched."""
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import package_windows as pkg


class SourceTests(unittest.TestCase):
    def test_filter_tests_and_build_inputs_ship_together(self):
        sources = set(pkg.source_files())
        for name in ("engine/src/shaders/vulkan/spk_fir_tile.comp",
                     "engine/src/shaders/vulkan/spk_spectral_epilogue.comp",
                     "engine/tests/gpu_ofx_filters.cpp",
                     "engine/tests/fixtures/windows/abi_probe.f32",
                     "engine/tests/fixtures/windows/abi_probe_params.json",
                     "ofx/third_party/openfx/Support/Library/ofxsImageEffect.cpp"):
            self.assertIn(name, sources)
        self.assertFalse(any(name.startswith("ofx/third_party/openfx/HostSupport/") for name in sources))


class PackageTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.build = self.root / "ofx/build"
        self.engine = self.root / "build/engine"
        self.bundle = self.build / "bundle" / pkg.BUNDLE
        self.resources = self.bundle / "Contents/Resources/engine"
        for field, value in (("ROOT", self.root), ("OFX", self.root / "ofx")):
            patcher = mock.patch.object(pkg, field, value)
            patcher.start()
            self.addCleanup(patcher.stop)
        patcher = mock.patch.object(pkg.subprocess, "run")
        self.probe = patcher.start()
        self.addCleanup(patcher.stop)
        self.cache = self.build / "CMakeCache.txt"
        self.write(self.cache, "SPEKTRALAB_OFX_TEST_ID:BOOL=OFF\n"
                   "SPEKTRALAB_CUDA_ROOT:PATH=C:/SDK\n"
                   f"SPEKTRALAB_ENGINE_BUILD:PATH={self.engine}\n")
        kernels = ["spk_ofx_input", "spk_ofx_present", "spk_iir_df_lines", "spk_iir_df_acc",
                   "spk_cctf_decode", "spk_cctf_encode_matrix", "spk_fir_tile",
                   "spk_spectral_epilogue", "spk_spectral_tile", "spk_print_highlights"]
        self.write(self.engine / "CMakeCache.txt",
                   "SPEKTRALAB_VULKAN_KERNELS:INTERNAL=" + ";".join(kernels))
        for kernel in kernels:
            for root in (self.engine / "resources", self.resources):
                self.write(root / "vulkan" / (kernel + ".spv"), kernel)
        for root in (self.root / "engine/resources", self.resources):
            self.write(root / "profiles/material.json", "{}")
        self.write(self.bundle / pkg.BINARY, "dummy")

    @staticmethod
    def write(path, content):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def test_exact_tree_requires_identity_probe(self):
        self.assertEqual(len(pkg.checked_files(self.build)), 12)
        self.probe.assert_called_once()
        self.assertTrue(self.probe.call_args.kwargs["check"])

    def test_test_identifier_or_wrong_build_mode(self):
        cache = self.cache.read_text(encoding="utf-8")
        for altered in [cache.replace("BOOL=OFF", "BOOL=ON"), cache.replace("C:/SDK", "")]:
            self.write(self.cache, altered)
            with self.assertRaises(ValueError):
                pkg.checked_files(self.build)
        self.probe.assert_not_called()

    def test_stale_shader_or_material(self):
        for relative in ["vulkan/spk_ofx_input.spv", "vulkan/spk_fir_tile.spv", "profiles/material.json"]:
            path = self.resources / relative
            original = path.read_bytes()
            path.write_bytes(b"outdated")
            with self.assertRaisesRegex(ValueError, "Stale bundled resource"):
                pkg.checked_files(self.build)
            path.write_bytes(original)
        self.probe.assert_not_called()

    def test_extra_file_or_missing_shader(self):
        shader = self.resources / "vulkan/spk_ofx_input.spv"
        other = self.resources / "stale.spv"
        other.write_bytes(shader.read_bytes())
        with self.assertRaisesRegex(ValueError, "Unexpected or missing"):
            pkg.checked_files(self.build)
        other.unlink()
        shader.unlink()
        with self.assertRaisesRegex(ValueError, "Unexpected or missing"):
            pkg.checked_files(self.build)
        self.probe.assert_not_called()

    def test_required_filter_and_transfer_shaders(self):
        path = self.engine / "CMakeCache.txt"
        good = path.read_text(encoding="utf-8")
        for shader in ("spk_cctf_decode", "spk_cctf_encode_matrix", "spk_fir_tile",
                       "spk_spectral_epilogue", "spk_spectral_tile", "spk_print_highlights"):
            # An old build can omit the same kernel from both the cache and the bundle.
            bundled = self.resources / "vulkan" / (shader + ".spv")
            bundled.unlink()
            path.write_text(good.replace(";" + shader, ""), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, shader):
                pkg.checked_files(self.build)
            self.write(bundled, shader)
        self.probe.assert_not_called()


if __name__ == "__main__":
    unittest.main()
