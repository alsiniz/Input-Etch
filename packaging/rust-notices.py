"""Copy dependency notices and source URLs from Cargo's resolved packages."""

import json
from pathlib import Path
import shutil
import sys


def main():
    root = Path(sys.argv[1]) / "rust"
    root.mkdir(parents=True, exist_ok=True)
    packages = json.load(sys.stdin)["packages"]
    with (root / "sources.tsv").open("w", encoding="utf-8") as manifest:
        for package in sorted(packages, key=lambda row: (row["name"], row["version"])):
            if not (package.get("source") or "").startswith("registry+"):
                continue
            name, version = package["name"], package["version"]
            package_root = Path(package["manifest_path"]).parent
            notices = sorted(path for path in package_root.iterdir() if path.is_file() and (
                path.name.upper().startswith(("LICENSE", "LICENCE", "COPYING", "NOTICE"))
                or path.name == package.get("license_file")
            ))
            if notices:
                destination = root / f"{name}-{version}"
                destination.mkdir(exist_ok=True)
                for notice in notices:
                    shutil.copyfile(notice, destination / notice.name)
            print(name, version, package["license"] or "",
                  f"https://crates.io/crates/{name}/{version}", sep="\t", file=manifest)


if __name__ == "__main__":
    main()
