"""Validate the fixed Linux archive, machine records and local Markdown links."""
import argparse
import gzip
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import re
import tarfile
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[1]
EXPORT = "21745be9d9719c0089f8fb0ce4a7e74f79abb8f995650419f0d2bce3d58bc5c9"


def require(test, detail):
    if not test:
        raise ValueError(detail)


def machine_metadata(evidence):
    records = sorted(evidence.rglob("machine.json"))
    require(records, "No archived machine records")
    for path in records:
        machine = json.loads(path.read_text(encoding="utf-8"))
        require(isinstance(machine, dict) and all(isinstance(value, str) for value in machine.values())
                and all(machine.get(key) for key in ("host", "os", "cpu_model", "allowed_cpus"))
                and all(path.with_name(name).is_file() for name in ("cpus.csv", "caches.csv")),
                f"Incomplete machine or topology record: {path.relative_to(evidence)}")
    print(f"Verified {len(records)} archived machine metadata records")


def linux_archive(evidence):
    archive = evidence / "docs/validation" / "linux-colab-evidence.tar.gz"
    data = archive.read_bytes()
    companion = archive.with_suffix(".gz.sha256").read_text(encoding="ascii").split()
    require(len(data) == 160992 and hashlib.sha256(data).hexdigest() == EXPORT and
            companion == [EXPORT, archive.name], "Linux export size or digest mismatch")
    seen = set()
    with tarfile.open(fileobj=io.BytesIO(gzip.decompress(data)), mode="r:") as tar:
        count = 0
        for member in tar:
            path = PurePosixPath(member.name)
            require(path.parts and path.parts[0] == "colab-evidence" and ".." not in path.parts and
                    "\\" not in member.name and ":" not in member.name and path not in seen and
                    (member.isdir() or member.isfile()), f"Unsafe or repeated archive member {path}")
            seen.add(path)
            if member.isfile():
                require(len(tar.extractfile(member).read()) == member.size, f"Short member {path}")
                count += 1
    require(count == 131, "Unexpected Linux evidence count")
    selected = {
        "environment.log", "release-ctest.log", "debug-ctest.log", "asan-ubsan-ctest.log",
        "tsan-probe.log", "asan-ubsan-probe.log", "sanitizer-probe.cpp", "verified-outputs.log",
        "one-cpu-image/placements.csv", "one-cpu-verified.log", "topology/cpus.csv",
        "topology/caches.csv", "topology/machine.csv",
    }
    require({PurePosixPath("colab-evidence") / name for name in selected} <= seen,
            "Linux archive is missing qualification evidence")
    print(f"Verified Linux archive size, SHA-256, {count} regular files and {len(selected)} required members")


def headings(path):
    found = set()
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        match = re.match(r"^#{1,6}\s+(.+)", line)
        if match:
            slug = re.sub(r"[^\w -]", "", match[1].lower().strip()).replace(" ", "-")
            found.add(slug)
    return found


def links(documents):
    targets = set()
    files = directories = fragments = external = 0
    for doc in documents:
        fenced = False
        for number, line in enumerate(doc.read_text(encoding="utf-8-sig").splitlines(), 1):
            if line.lstrip().startswith("```"):
                fenced = not fenced
                continue
            if fenced:
                continue
            for raw in re.findall(r"\]\(([^)]+)\)", line):
                link = urlsplit(raw)
                if link.scheme in {"http", "https"}:
                    external += 1
                    continue
                context = f"{doc.relative_to(ROOT)} line {number} -> {raw}"
                require(not link.scheme and not link.netloc and not Path(link.path).is_absolute(), context)
                target = (doc.parent / unquote(link.path)).resolve() if link.path else doc
                require(target.is_relative_to(ROOT) and target.exists(), context)
                if link.path:
                    folder = doc.parent
                    for part in unquote(link.path).split("/"):
                        if part == "..":
                            folder = folder.parent
                        elif part and part != ".":
                            require(part in {entry.name for entry in folder.iterdir()}, context)
                            folder = folder / part
                targets.add(target)
                if target.is_dir():
                    directories += 1
                else:
                    files += 1
                if link.fragment:
                    require(unquote(link.fragment) in headings(target), context)
                    fragments += 1
    print(f"{len(documents)} Markdown files, {files} file links, {directories} directory links, "
          f"{len(targets)} distinct local targets, {fragments} fragments, {external} external URLs unchecked")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-root", type=Path, help="also verify the Linux archive and machine records in this external bundle")
    args = parser.parse_args()
    if args.evidence_root:
        archive = args.evidence_root / "docs/validation/linux-colab-evidence.tar.gz"
        for path in (archive, archive.with_suffix(".gz.sha256")):
            if not path.is_file():
                parser.error(f"missing evidence: {path}")
        try:
            linux_archive(args.evidence_root)
            machine_metadata(args.evidence_root)
        except ValueError as error:
            parser.error(str(error))
    links(sorted(ROOT.rglob("*.md")))
