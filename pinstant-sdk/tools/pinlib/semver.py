# SPDX-License-Identifier: MIT
"""Versions and cargo-style requirements for the library registry (SDK docs/libraries-design.md).

Versions are MAJOR.MINOR.PATCH integers (missing parts = 0; no pre-releases).
A requirement is comma-separated comparators, all of which must hold:
  "1.2" / "^1.2"  >=1.2.0, <2.0.0      (^0.2 -> <0.3.0, ^0.0.3 -> <0.0.4)
  "~1.2"          >=1.2.0, <1.3.0      (~1 -> <2.0.0)
  "=1.2.3"        exactly (=1.2 -> >=1.2.0, <1.3.0)
  ">=1.0", ">1.2" (>=1.3.0), "<2.0", "<=1.2" (<1.3.0), "*"
The same module is in the marketplace server (server/app/semver.py); keep them identical.
"""
import re

_V = re.compile(r"^(\d{1,6})(?:\.(\d{1,6}))?(?:\.(\d{1,6}))?$")
_C = re.compile(r"^\s*(\^|~|=|>=|<=|>|<)?\s*(\*|\d[\d.]*)\s*$")


class VersionError(ValueError):
    pass


def parse_version(s, partial=False):
    """'1.2.3' -> (1, 2, 3). partial=True also returns how many parts were given."""
    m = _V.match(str(s).strip())
    if not m:
        raise VersionError(f"bad version '{s}' (want MAJOR.MINOR.PATCH)")
    parts = [int(x) for x in m.groups() if x is not None]
    v = tuple(parts + [0] * (3 - len(parts)))
    return (v, len(parts)) if partial else v


def fmt(v):
    return ".".join(str(x) for x in v)


def _bump(v, n):
    """Smallest version above every version that starts with the first n parts of v."""
    if n == 0:
        return None
    if n == 1:
        return (v[0] + 1, 0, 0)
    if n == 2:
        return (v[0], v[1] + 1, 0)
    return (v[0], v[1], v[2] + 1)


def _comparator(op, txt):
    """-> list of (lo, lo_inclusive, hi) bounds: lo <= v < hi (None = open)."""
    if txt == "*":
        if op not in (None, "^", "=", "~", ">="):
            raise VersionError(f"bad requirement '{op}{txt}'")
        return (None, None)
    v, n = parse_version(txt, partial=True)
    if op in (None, "^"):
        if v[0] > 0 or n == 1:
            hi = (v[0] + 1, 0, 0)
        elif v[1] > 0 or n == 2:
            hi = (0, v[1] + 1, 0)
        else:
            hi = (0, 0, v[2] + 1)
        return (v, hi)
    if op == "~":
        return (v, _bump(v, 1 if n == 1 else 2))
    if op == "=":
        return (v, _bump(v, n))
    if op == ">=":
        return (v, None)
    if op == ">":
        return (_bump(v, n), None)
    if op == "<":
        return (None, v)
    if op == "<=":
        return (None, _bump(v, n))
    raise VersionError(f"bad operator {op}")


def parse_req(s):
    """'>=1.0, <2.0' -> (lo, hi) with lo <= v < hi (None = open). Raises VersionError."""
    s = str(s or "").strip()
    if not s:
        raise VersionError("empty requirement")
    lo, hi = None, None
    for part in s.split(","):
        m = _C.match(part)
        if not m:
            raise VersionError(f"bad requirement '{part.strip()}' in '{s}'")
        a, b = _comparator(m.group(1), m.group(2))
        if a is not None and (lo is None or a > lo):
            lo = a
        if b is not None and (hi is None or b < hi):
            hi = b
    return lo, hi


def matches(req, version):
    lo, hi = parse_req(req) if isinstance(req, str) else req
    v = parse_version(version) if isinstance(version, str) else version
    return (lo is None or v >= lo) and (hi is None or v < hi)


def check_req(s):
    """Validate; returns the normalised string."""
    parse_req(s)
    return ", ".join(p.strip() for p in str(s).split(","))
