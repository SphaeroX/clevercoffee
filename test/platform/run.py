"""Baut und startet die PC-Tests der Plattformlogik: python test/platform/run.py

Braucht g++ und einmal "pio run" vorher (laedt cJSON nach managed_components).
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CJSON = ROOT / "managed_components" / "espressif__cjson" / "cJSON"
FLAGS = ["-Wall", "-Wextra", "-Werror", "-O1", "-g", "-D_GLIBCXX_ASSERTIONS"]
IDF_HEADERS = ["driver/gpio.h", "esp_random.h", "esp_task_wdt.h", "esp_timer.h",
               "freertos/FreeRTOS.h", "freertos/queue.h", "freertos/semphr.h", "freertos/task.h"]


def main() -> int:
    if not (CJSON / "cJSON.c").is_file():
        sys.exit(f"cJSON fehlt unter {CJSON}, bitte zuerst 'pio run' ausführen")
    includes = [f"-I{ROOT / 'src'}", f"-I{ROOT / 'components/core/include'}", f"-I{ROOT / 'components/scale/include'}",
                f"-I{ROOT / 'test/platform'}", f"-I{CJSON}"]
    core = sorted((ROOT / "components/core").glob("*.cpp"))
    logic = sorted((ROOT / "src/logic").glob("*.cpp"))
    with tempfile.TemporaryDirectory() as tmp:
        cjson = Path(tmp) / "cjson.o"
        subprocess.run(["gcc", "-c", "-O1", str(CJSON / "cJSON.c"), "-o", str(cjson)], check=True)
        fakes = Path(tmp) / "idf"
        for name in IDF_HEADERS:
            (fakes / name).parent.mkdir(parents=True, exist_ok=True)
            (fakes / name).write_text('#include "fake_idf.h"\n')

        def run(test: str, sources: list, *flags: str) -> int:
            exe = Path(tmp) / f"{test}.exe"
            files = [ROOT / "test/platform" / f"{test}.cpp", *sources, *logic, cjson]
            subprocess.run(["g++", "-std=c++20", *FLAGS, *flags, *includes, *map(str, files), "-static", "-o", str(exe)], check=True)
            return subprocess.run([str(exe)]).returncode

        failed = run("test", [ROOT / "components/core/types.cpp", ROOT / "components/core/grind.cpp"])
        # Wie in der Firmware (src/CMakeLists.txt): unvollstaendige Initialisierer sind dort Absicht.
        failed |= run("test_control", [ROOT / "src/control.cpp", *core], f"-I{fakes}", "-Wno-missing-field-initializers")
        return failed


if __name__ == "__main__":
    sys.exit(main())
