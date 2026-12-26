"""Small native regression tests for resampling and browser PCM writeahead.

Run with: python3 -m unittest -v web.test_resampler
Requires a C/C++ toolchain, but no engine build, browser or song assets.
For AddressSanitizer/UBSan, set OPENITG_RESAMPLER_SANITIZE=1 on Linux.
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCES = (
    "RageSoundReader_Resample_Good.cpp",
    "RageSoundReader_Resample_Good.h",
    "RageSoundReader.h",
    "RageSoundReader_Resample.h",
    "RageSoundReader_Resample_Fast.cpp",
    "RageSoundReader_Resample_Fast.h",
    "RageSoundResampler.cpp",
    "RageSoundResampler.h",
    "libresample/include/libresample.h",
    "libresample/src/resample.c",
    "libresample/src/resample_defs.h",
    "libresample/src/filterkit.c",
    "libresample/src/filterkit.h",
    "libresample/src/resamplesubs.c",
)
# Isolate only unrelated engine infrastructure. The reader, its public
# interface and all resampling/filter code are copied unchanged from src.
GLOBAL = r"""
#pragma once
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <stdexcept>
#include <alloca.h>
using std::string;
using std::vector;
using std::min;
#define ASSERT(x) assert(x)
struct RageException {
    static void Throw(const char* x) { throw std::runtime_error(x); }
};
"""
UTIL = r"""
#pragma once
inline float clamp(float x, int lo, int hi) {
    return x < lo ? lo : x > hi ? hi : x;
}
"""


class ResamplerRegressionTest(unittest.TestCase):
    def test_native_actor_effect_timing(self):
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        with tempfile.TemporaryDirectory(prefix="openitg-actor-effect-") as directory:
            executable = Path(directory) / "effect_timing_regression"
            subprocess.run(cxx + ["-std=c++11", "-O2",
                "-I", str(ROOT / "src"),
                str(ROOT / "web/effect_timing_regression.cpp"),
                "-o", str(executable)], check=True, timeout=30)
            subprocess.run([str(executable)], check=True, timeout=10)

    def test_browser_audio_writeahead(self):
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        with tempfile.TemporaryDirectory(prefix="openitg-audio-writeahead-") as directory:
            executable = Path(directory) / "audio_writeahead_regression"
            subprocess.run(cxx + ["-std=c++11", "-O2",
                "-I", str(ROOT / "src/arch/Sound"),
                str(ROOT / "web/audio_writeahead_regression.cpp"),
                "-o", str(executable)], check=True, timeout=30)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())

    def test_native_resampler(self):
        cc = shlex.split(os.environ.get("CC", "cc"))
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        flags = ["-O1", "-g"]
        link_flags = []
        if os.environ.get("OPENITG_RESAMPLER_SANITIZE") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie"]
            link_flags += ["-no-pie"]
        with tempfile.TemporaryDirectory(prefix="openitg-resampler-") as directory:
            tmp = Path(directory)
            for name in SOURCES:
                target = tmp / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / "src" / name, target)
            for name, content in (
                ("global.h", GLOBAL),
                ("RageUtil.h", UTIL),
                ("libresample/src/config.h", "#define HAVE_INTTYPES_H 1\n"),
            ):
                (tmp / name).write_text(content, encoding="utf-8")
            objects = []
            for name in ("resample", "filterkit", "resamplesubs"):
                obj = tmp / (name + ".o")
                subprocess.run(cc + flags + ["-c", str(tmp / "libresample/src" / (name + ".c")),
                                             "-o", str(obj)], check=True, timeout=60)
                objects.append(str(obj))
            executable = tmp / "resampler_regression"
            subprocess.run(cxx + flags + link_flags + [
                "-std=c++11", "-I", str(tmp),
                str(tmp / "RageSoundReader_Resample_Good.cpp"),
                str(ROOT / "web/resampler_regression.cpp"),
                *objects, "-lm", "-o", str(executable),
            ], check=True, timeout=60)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())
            fast_executable = tmp / "fast_resampler_regression"
            subprocess.run(cxx + flags + link_flags + [
                "-std=c++11", "-I", str(tmp),
                str(tmp / "RageSoundResampler.cpp"),
                str(tmp / "RageSoundReader_Resample_Fast.cpp"),
                str(ROOT / "web/fast_resampler_regression.cpp"),
                "-o", str(fast_executable),
            ], check=True, timeout=60)
            fast = subprocess.run([str(fast_executable)], capture_output=True, text=True, timeout=20)
            self.assertEqual(fast.returncode, 0, fast.stdout + fast.stderr)
            print(fast.stdout.strip())


if __name__ == "__main__":
    unittest.main()

