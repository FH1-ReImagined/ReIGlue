"""Run the production D3D12 upload pools on the CPU with a fake device and a failed Map.

Run directly with a C++20 compiler on PATH, or via pytest. Use a developer prompt on Windows.
"""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def test_upload_page_map_failure_and_retry():
    compiler = os.environ.get("CXX", "cl" if os.name == "nt" else "c++")
    with tempfile.TemporaryDirectory(prefix="upload-pool-") as directory:
        build = Path(directory)
        # The fixture supplies these interfaces. Keep both production .cpp files and pool headers.
        for name in ("assert", "logging", "ui/d3d12/d3d12_provider", "ui/d3d12/d3d12_util"):
            stub = build / "rex" / (name + ".h")
            stub.parent.mkdir(parents=True, exist_ok=True)
            stub.touch()
        source = Path(__file__).resolve().with_suffix(".cpp")
        binary = build / ("pool.exe" if os.name == "nt" else "pool")
        includes = (build, ROOT / "src", ROOT / "include")
        if Path(compiler).stem.lower() in ("cl", "clang-cl"):
            args = ["/nologo", "/std:c++20", "/EHsc", *(f"/I{p}" for p in includes)]
            args.extend([str(source), f"/Fe:{binary}"])
        else:
            args = ["-std=c++20", *(f"-I{p}" for p in includes), str(source), "-o", str(binary)]
        subprocess.run([compiler, *args], cwd=build, check=True, timeout=60)
        subprocess.run([str(binary)], cwd=build, check=True, timeout=10)


if __name__ == "__main__":
    test_upload_page_map_failure_and_retry()
