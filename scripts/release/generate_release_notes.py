#!/usr/bin/env python3
"""Generate release notes from the verified archive metadata."""

import argparse
import json
import pathlib
import tarfile
import zipfile


def metadata_from_archive(path):
    if path.name.endswith((".tar.gz", ".tgz")):
        with tarfile.open(str(path), "r:gz") as archive:
            members = [item for item in archive.getmembers()
                       if item.name.endswith("/RELEASE-METADATA.json") or
                       item.name == "RELEASE-METADATA.json"]
            if len(members) != 1:
                raise ValueError("archive must contain one RELEASE-METADATA.json: {}".format(path))
            stream = archive.extractfile(members[0])
            return json.loads(stream.read().decode("utf-8"))
    if path.name.endswith(".zip"):
        with zipfile.ZipFile(str(path)) as archive:
            names = [name for name in archive.namelist()
                     if name.endswith("/RELEASE-METADATA.json") or name == "RELEASE-METADATA.json"]
            if len(names) != 1:
                raise ValueError("archive must contain one RELEASE-METADATA.json: {}".format(path))
            return json.loads(archive.read(names[0]).decode("utf-8"))
    raise ValueError("unsupported release archive: {}".format(path))


def environment_text(document):
    values = document.get("build_environment", {})
    if not isinstance(values, dict) or not values:
        raise ValueError("archive metadata has no build_environment")
    return "; ".join("{}={}".format(key, values[key]) for key in sorted(values))


def generate(args):
    archives = sorted(path for path in args.assets_dir.iterdir()
                      if path.is_file() and path.name.startswith("pm-tiny-") and
                      path.name.endswith((".tar.gz", ".tgz", ".zip")))
    if not archives:
        raise ValueError("no release archives found")
    documents = [metadata_from_archive(path) for path in archives]
    versions = {item.get("version") for item in documents}
    if versions != {args.version}:
        raise ValueError("archive versions do not match {}: {}".format(args.version, sorted(versions)))
    lines = [
        "# PM_Tiny {}".format(args.version), "", "## Compatibility", "",
        args.compatibility_notice, "", args.migration_note, "",
        "## AI-assisted development", "",
        "This release used OpenAI Codex ({}) to assist programming, testing, and release checks.".format(
            args.ai_model), "", "## Build environments", "",
        "The prebuilt assets are limited to the tested targets below:", "",
        "| Asset | Architecture | Build environment | Compatibility |",
        "| --- | --- | --- | --- |",
    ]
    for path, document in zip(archives, documents):
        compatibility = document.get("compatibility") or {}
        boundary = "; ".join("{} <= {}".format(key, compatibility[key])
                              for key in sorted(compatibility)) or "See platform/API fields in metadata"
        if document.get("android_api"):
            boundary = "Android API {}".format(document["android_api"])
        lines.append("| `{}` | `{}` | {} | {} |".format(
            path.name, document.get("architecture", "unknown"),
            environment_text(document), boundary))
    lines.extend([
        "", "Each archive contains `RELEASE-METADATA.json` with the source commit and exact build metadata.",
        "`SHA256SUMS` contains the archive checksums.", "",
        "Do not treat these binaries as compatible with other operating systems, CPU architectures, "
        "C/C++ runtimes, SDK/API levels, or compiler toolchains. Build PM_Tiny from source for any "
        "environment outside the table and validate it on that target.", "",
    ])
    args.output.write_text("\n".join(lines), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--assets-dir", type=pathlib.Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--compatibility-notice", required=True)
    parser.add_argument("--migration-note", required=True)
    parser.add_argument("--ai-model", required=True)
    args = parser.parse_args()
    generate(args)


if __name__ == "__main__":
    main()
