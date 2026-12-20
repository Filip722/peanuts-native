# SPDX-License-Identifier: GPL-3.0-only
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

if __package__:
    from . import native_tools
else:
    import native_tools


class NativeToolTests(unittest.TestCase):
    def test_direct_ndk_version_directory_and_sdk(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk = Path(tmp)
            ndk = sdk / "ndk/28.2.13676358"
            tools = ndk / "toolchains/llvm/prebuilt" / native_tools._ndk_host_tag() / "bin"
            tools.mkdir(parents=True)
            clang = tools / ("aarch64-linux-android33-clang.cmd" if os.name == "nt" else "aarch64-linux-android33-clang")
            clang.touch()
            for key, root in (("ANDROID_NDK_HOME", ndk), ("NDK_HOME", ndk.parent), ("ANDROID_HOME", sdk)):
                env = {key: str(root), "HOME": str(sdk), "USERPROFILE": str(sdk)}
                with self.subTest(key=key), patch.dict(os.environ, env, clear=True):
                    self.assertEqual(native_tools.find_ndk_clang(), clang)
