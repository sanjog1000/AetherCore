"""Materialize the experimental source in a fresh directory outside the checkout."""
import argparse
from pathlib import Path
import shutil
import subprocess


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PATCH = HERE / "critical-path.patch"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path, help="new experimental source directory")
    args = parser.parse_args()
    target = args.destination.resolve()
    if target.is_relative_to(ROOT) or target.exists():
        parser.error("choose a nonexistent destination outside the public tree")
    git = shutil.which("git")
    if not git:
        parser.error("git is required for local patch application")

    target.mkdir(parents=True)
    sources = [ROOT / "CMakeLists.txt"]
    for folder in ("include", "src", "examples", "tools", "tests"):
        sources.extend(p for p in (ROOT / folder).rglob("*")
                       if p.suffix in {".cpp", ".hpp", ".cmake"} or p.name == "CMakeLists.txt")
    for source in sources:
        dest = target / source.relative_to(ROOT)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, dest)
    for name in ("run.py", "analyze.py", "matrix.json", "README.md"):
        shutil.copyfile(HERE / name, target / name)

    for flags in (["--check"], []):
        subprocess.run([git, "apply", "--whitespace=nowarn", *flags, str(PATCH)],
                       cwd=target, check=True)
    print(f"Prepared {target}")


if __name__ == "__main__":
    main()
