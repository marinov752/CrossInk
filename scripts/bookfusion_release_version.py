#!/usr/bin/env python3
"""Next release version of the CrossInk BookFusion fork: <CrossInk version>.<build>.

Used by .github/workflows/bookfusion-release.yml. The X4 Pro compares four
numeric segments and installs only a higher version, so a release that is not
above the repository's current latest release would stall updates (and would
move "latest" backwards). This script therefore refuses such a version.

Usage:
  bookfusion_release_version.py --base 2.0.0 --latest v2.0.0.3 < tags.txt

  --base    the [crossink] version of platformio.ini (three numeric segments)
  --latest  tag of the repository's current latest release ("" when there is none)
  stdin     the repository's tags, one per line

Prints the version without the leading "v". Exit code 1 with a message on
stderr when no safe version exists.
"""
import argparse
import re
import sys

BASE_RE = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+")
TAG_RE = re.compile(r"v([0-9]+(?:\.[0-9]+){2,3})")


class VersionError(ValueError):
    pass


def parse_tag(tag):
    """(major, minor, patch, build) of a vX.Y.Z or vX.Y.Z.B tag, or None."""
    match = TAG_RE.fullmatch(tag.strip())
    if not match:
        return None
    parts = [int(part) for part in match.group(1).split(".")]
    while len(parts) < 4:
        parts.append(0)
    return tuple(parts)


def next_version(base, tags, latest):
    """The version to release: base.(highest existing build + 1), above `latest`."""
    if not BASE_RE.fullmatch(base):
        raise VersionError(f"Unexpected [crossink] version '{base}' in platformio.ini")
    base_parts = tuple(int(part) for part in base.split("."))
    last = 0
    for tag in tags:
        parsed = parse_tag(tag)
        if parsed and parsed[:3] == base_parts:
            last = max(last, parsed[3])
    candidate = base_parts + (last + 1,)
    latest = (latest or "").strip()
    if latest:
        current = parse_tag(latest)
        if current is None:
            raise VersionError(f"The latest release '{latest}' is not a vX.Y.Z[.B] version: refusing to release")
        if candidate <= current:
            raise VersionError(
                f"v{'.'.join(map(str, candidate))} is not above the latest release {latest}: "
                "the X4 Pro would not install it. Raise the [crossink] version or restore the missing tags."
            )
    return ".".join(str(part) for part in candidate)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--base", required=True)
    parser.add_argument("--latest", default="")
    args = parser.parse_args(argv)
    tags = [line for line in sys.stdin.read().splitlines() if line.strip()]
    try:
        print(next_version(args.base, tags, args.latest))
    except VersionError as error:
        print(f"::error::{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
