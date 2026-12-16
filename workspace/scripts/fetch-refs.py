#!/usr/bin/env python3
"""Download a few pinned reference files through the GitHub contents API.

raw.githubusercontent.com is unreliable from this host, the API path is not.
Paths are relative to the working copy of this workspace.
"""
import base64
import json
import pathlib
import sys
import time
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent

# (repo, ref, repo path, local path)
FILES = [
    ("yyx2025/UniXNU-vermeer", "main", "board.toml", "refs/board-vermeer.toml"),
    ("Allenwdk/UniXNU-uke", "main", "board.toml", "refs/board-uke.toml"),
    ("Project-Silicium/Mu-Silicium", "main", "Platforms/Xiaomi/nuwaPkg/nuwa.dsc", "refs/nuwaPkg/nuwa.dsc"),
    ("Project-Silicium/Mu-Silicium", "main", "Platforms/Xiaomi/nuwaPkg/nuwa.fdf", "refs/nuwaPkg/nuwa.fdf"),
    ("Project-Silicium/Mu-Silicium", "main", "Platforms/Xiaomi/nuwaPkg/DeviceBuild.py", "refs/nuwaPkg/DeviceBuild.py"),
    ("LineageOS/android_kernel_xiaomi_sm8550-devicetrees", "lineage-22.2",
     "qcom/nuwa-sm8550.dtsi", "refs/nuwa/nuwa-sm8550.dtsi"),
    ("LineageOS/android_kernel_xiaomi_sm8550-devicetrees", "lineage-22.2",
     "qcom/nuwa-pinctrl.dtsi", "refs/nuwa/nuwa-pinctrl.dtsi"),
    ("LineageOS/android_kernel_xiaomi_sm8550-devicetrees", "lineage-22.2",
     "qcom/display/display/nuwa-sde-display-mtp.dtsi", "refs/nuwa/nuwa-sde-display-mtp.dtsi"),
    ("LineageOS/android_kernel_xiaomi_sm8550-devicetrees", "lineage-22.2",
     "qcom/display/display/nuwa-sde-display-mtp-overlay.dts", "refs/nuwa/nuwa-sde-display-mtp-overlay.dts"),
    ("UniXNU/UniXNU-sheng", "main", "scripts/make-sheng-adt.py", "refs/sheng/make-sheng-adt.py"),
    ("UniXNU/UniXNU-sheng", "main", "configs/sheng_defconfig", "refs/sheng/sheng_defconfig"),
]


def fetch(repo, ref, path, tries=4):
    url = f"https://api.github.com/repos/{repo}/contents/{path}?ref={ref}"
    last = None
    for i in range(tries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "nuwa-port-fetch"})
            with urllib.request.urlopen(req, timeout=30) as r:
                data = json.load(r)
            return base64.b64decode(data["content"])
        except Exception as exc:  # noqa: BLE001 - retry on anything transient
            last = exc
            time.sleep(1.5 * (i + 1))
    raise SystemExit(f"failed: {repo}:{path}: {last}")


def main():
    for repo, ref, path, local in FILES:
        dest = ROOT / local
        dest.parent.mkdir(parents=True, exist_ok=True)
        blob = fetch(repo, ref, path)
        dest.write_bytes(blob)
        print(f"{len(blob):>8}  {local}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
