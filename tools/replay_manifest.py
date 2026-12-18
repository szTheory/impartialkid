#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Validate a committed Channel F replay batch manifest.

The manifest is reviewed data, not generated output: it names each title's
catalog identity, bounds status, calibration provenance and checkpoint. This
module reads and validates it, projects it into the legacy title shape the
harness uses, and builds the batch report summary. It is Python standard
library only.

A calibrated row asserts its bounds. A structural row is an observation and is
never recorded as a pass.
"""

import json
import re
from pathlib import Path

SCHEMA = "impartialkid-replay-batch-v1"
SUMMARY_SCHEMA = "impartialkid-replay-report-summary-v1"
MAX_MANIFEST_BYTES = 1024 * 1024
MAX_TITLES = 64
MIN_FRAMES, MAX_FRAMES = 1, 600
PANEL_START = 0x08
PRESS_HOLD_FRAMES = 20
CART_BASE = 0x0800
KEY_PATTERN = re.compile(r"[a-z0-9-]+")
CRC_PATTERN = re.compile(r"[0-9a-f]{8}")
ADDRESS_PATTERN = re.compile(r"[0-9a-f]{4}")
SHA256_PATTERN = re.compile(r"[0-9a-f]{64}")
DATE_PATTERN = re.compile(r"\d{4}-\d{2}-\d{2}")
DRIVE_PATTERN = re.compile(r"[A-Za-z]:")
STATUSES = ("calibrated", "structural")
SOURCES = ("observed", "recorded-evidence")
CATEGORIES = ("two_player", "panel_key")


class Refusal(Exception):
    """The manifest cannot be trusted."""


class UsageError(Exception):
    pass


def structural_bounds(frames):
    """The permissive observe shape a structural row projects into."""
    return {
        "frames": frames,
        "max_first_cart_fetch_frame": frames,
        "first_cart_fetch_address": None,
        "max_first_mixed_frame": frames,
        "press": (PANEL_START, 0, 0),
        "press_frame": frames // 2,
        "press_hold": PRESS_HOLD_FRAMES,
        "max_response_frames": frames - frames // 2,
        "response_required": False,
    }


def _is_integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _bare_file_name(value):
    """True for a single file name that cannot escape the carts directory."""
    if not isinstance(value, str) or not value or "\x00" in value:
        return False
    if "/" in value or "\\" in value or ".." in value:
        return False
    if DRIVE_PATTERN.match(value):
        return False
    return True


def _read_bounded(path, label):
    path = Path(path)
    if not path.is_file():
        raise Refusal(f"{path}: {label} is missing")
    with path.open("rb") as source:
        raw = source.read(MAX_MANIFEST_BYTES + 1)
    if len(raw) > MAX_MANIFEST_BYTES:
        raise Refusal(f"{path}: {label} is larger than {MAX_MANIFEST_BYTES} bytes")
    return raw


def _load_catalog(path):
    """Return the admitted entries of the catalog keyed by name."""
    raw = _read_bounded(path, "catalog")
    try:
        document = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise Refusal(f"{path}: malformed JSON ({error})") from error
    entries = document.get("entries") if isinstance(document, dict) else None
    if not isinstance(entries, list):
        raise Refusal(f"{path}: catalog has no entries")
    admitted = {}
    for entry in entries:
        if not isinstance(entry, dict) or not isinstance(entry.get("name"), str):
            raise Refusal(f"{path}: catalog entry is malformed")
        if entry.get("admitted") is True:
            admitted[entry["name"]] = entry
    return admitted


def _validate_bounds(key, bounds, size):
    if not isinstance(bounds, dict):
        raise Refusal(f"{key}: bounds must be an object")
    status = bounds.get("status")
    if status not in STATUSES:
        raise Refusal(f"{key}: bounds status must be calibrated or structural")
    frames = bounds.get("frames")
    if not _is_integer(frames) or not MIN_FRAMES <= frames <= MAX_FRAMES:
        raise Refusal(f"{key}: frames must be between {MIN_FRAMES} and {MAX_FRAMES}")
    press = bounds.get("press")
    if not isinstance(press, list) or len(press) != 3 or not all(
            _is_integer(value) and 0 <= value <= 255 for value in press):
        raise Refusal(f"{key}: press must be three integers between 0 and 255")
    press_frame = bounds.get("press_frame")
    if not _is_integer(press_frame) or not 1 <= press_frame <= frames - 1:
        raise Refusal(f"{key}: press_frame must be between 1 and {frames - 1}")
    hold = bounds.get("press_hold")
    if not _is_integer(hold) or not 0 <= hold <= frames:
        raise Refusal(f"{key}: press_hold must be between 0 and {frames}")
    if press_frame + hold > frames:
        raise Refusal(f"{key}: press_frame plus press_hold must not exceed frames")
    fetch = bounds.get("max_first_cart_fetch_frame")
    if not _is_integer(fetch) or not 1 <= fetch <= frames:
        raise Refusal(f"{key}: max_first_cart_fetch_frame must be between 1 and {frames}")
    address = bounds.get("first_cart_fetch_address")
    if address is not None:
        if not isinstance(address, str) or not ADDRESS_PATTERN.fullmatch(address):
            raise Refusal(f"{key}: first_cart_fetch_address must be four lowercase hex digits or null")
        if not CART_BASE <= int(address, 16) < CART_BASE + size:
            raise Refusal(f"{key}: first_cart_fetch_address is outside the cartridge window")
    mixed = bounds.get("max_first_mixed_frame")
    if not _is_integer(mixed) or not 1 <= mixed <= frames:
        raise Refusal(f"{key}: max_first_mixed_frame must be between 1 and {frames}")
    response = bounds.get("max_response_frames")
    if not _is_integer(response) or not 0 <= response <= frames - press_frame:
        raise Refusal(f"{key}: max_response_frames must be between 0 and {frames - press_frame}")
    if not isinstance(bounds.get("response_required"), bool):
        raise Refusal(f"{key}: response_required must be a boolean")


def _validate_calibration(key, calibration):
    if not isinstance(calibration, dict):
        raise Refusal(f"{key}: a calibrated row needs a calibration object")
    source = calibration.get("source")
    if source not in SOURCES:
        raise Refusal(f"{key}: calibration source must be observed or recorded-evidence")
    route = calibration.get("route")
    if not isinstance(route, str) or not route.strip():
        raise Refusal(f"{key}: calibration route must be a non-empty string")
    observed = calibration.get("observed")
    if not isinstance(observed, dict) or not observed:
        raise Refusal(f"{key}: calibration observed must be a non-empty object")
    for name, value in observed.items():
        if not _is_integer(value) or value < 0:
            raise Refusal(f"{key}: calibration observed {name} must be a non-negative integer")
    if source == "observed":
        digest = calibration.get("core_sha256")
        if not isinstance(digest, str) or not SHA256_PATTERN.fullmatch(digest):
            raise Refusal(f"{key}: calibration core_sha256 must be a 64-digit lowercase SHA-256")
        date = calibration.get("date")
        if not isinstance(date, str) or not DATE_PATTERN.fullmatch(date):
            raise Refusal(f"{key}: calibration date must be an ISO date")


def _validate_title(index, row, entries):
    if not isinstance(row, dict):
        raise Refusal(f"titles[{index}]: row is not an object")
    key = row.get("key")
    if not isinstance(key, str) or not KEY_PATTERN.fullmatch(key):
        raise Refusal(f"titles[{index}]: key must match [a-z0-9-]+")
    if not isinstance(row.get("label"), str) or not row["label"].strip():
        raise Refusal(f"{key}: label must be a non-empty string")
    if not _bare_file_name(row.get("file")):
        raise Refusal(f"{key}: file must be a bare basename")
    catalog_name = row.get("catalog")
    if not isinstance(catalog_name, str) or catalog_name not in entries:
        raise Refusal(f"{key}: catalog entry {catalog_name!r} is not admitted")
    identity = row.get("identity")
    if not isinstance(identity, dict):
        raise Refusal(f"{key}: identity must be an object")
    size = identity.get("size")
    crc = identity.get("crc32")
    if not _is_integer(size) or size <= 0:
        raise Refusal(f"{key}: identity size must be a positive integer")
    if not isinstance(crc, str) or not CRC_PATTERN.fullmatch(crc):
        raise Refusal(f"{key}: identity crc32 must be eight lowercase hex digits")
    entry = entries[catalog_name]
    if entry.get("size") != size or entry.get("crc32") != crc:
        raise Refusal(f"{key}: identity does not match catalog entry {catalog_name}")
    bounds = row.get("bounds")
    _validate_bounds(key, bounds, size)
    if bounds["status"] == "calibrated":
        _validate_calibration(key, row.get("calibration"))
    elif "calibration" in row:
        raise Refusal(f"{key}: a structural row must not carry calibration")
    checkpoint = row.get("checkpoint")
    if not isinstance(checkpoint, str) or not checkpoint.strip() or len(checkpoint) > 500:
        raise Refusal(f"{key}: checkpoint must be a non-empty string of at most 500 characters")
    categories = row.get("categories")
    if not isinstance(categories, list) or len(set(categories)) != len(categories):
        raise Refusal(f"{key}: categories must be a list of unique values")
    for category in categories:
        if category not in CATEGORIES:
            raise Refusal(f"{key}: unknown category {category!r}")
    return key, categories


def load_batch(path, catalog_path):
    """Read, bound and validate a batch manifest against the committed catalog."""
    raw = _read_bounded(path, "manifest")
    try:
        document = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise Refusal(f"{path}: malformed JSON ({error})") from error
    if not isinstance(document, dict):
        raise Refusal(f"{path}: manifest root is not an object")
    if document.get("schema") != SCHEMA:
        raise Refusal(f"{path}: schema is not {SCHEMA}")
    batch = document.get("batch")
    if not isinstance(batch, str) or not batch.strip():
        raise Refusal(f"{path}: batch must be a non-empty string")
    titles = document.get("titles")
    if not isinstance(titles, list) or not titles:
        raise Refusal(f"{path}: manifest has no titles")
    if len(titles) > MAX_TITLES:
        raise Refusal(f"{path}: manifest has more than {MAX_TITLES} titles")
    entries = _load_catalog(catalog_path)
    keys, files, categories = set(), set(), set()
    for index, row in enumerate(titles):
        key, row_categories = _validate_title(index, row, entries)
        if key in keys:
            raise Refusal(f"{key}: duplicate title key")
        keys.add(key)
        name = row["file"]
        if name in files:
            raise Refusal(f"{key}: duplicate title file {name}")
        files.add(name)
        categories.update(row_categories)
    for required in CATEGORIES:
        if required not in categories:
            raise Refusal(f"{titles[-1]['key']}: no title is categorised {required}")
    return document


def _normalize_bounds(bounds):
    if bounds["status"] == "structural":
        return structural_bounds(bounds["frames"])
    address = bounds["first_cart_fetch_address"]
    return {
        "frames": bounds["frames"],
        "max_first_cart_fetch_frame": bounds["max_first_cart_fetch_frame"],
        "first_cart_fetch_address": None if address is None else int(address, 16),
        "max_first_mixed_frame": bounds["max_first_mixed_frame"],
        "press": tuple(bounds["press"]),
        "press_frame": bounds["press_frame"],
        "press_hold": bounds["press_hold"],
        "max_response_frames": bounds["max_response_frames"],
        "response_required": bounds["response_required"],
    }


def titles_from_batch(batch):
    """Project a validated batch into the legacy title mapping."""
    titles = {}
    for row in batch["titles"]:
        titles[row["key"]] = {
            "label": row["label"],
            "file": row["file"],
            "size": row["identity"]["size"],
            "crc": int(row["identity"]["crc32"], 16),
            "bounds": _normalize_bounds(row["bounds"]),
            "bounds_status": row["bounds"]["status"],
            "checkpoint": row["checkpoint"],
            "categories": list(row["categories"]),
            "calibration": row.get("calibration"),
        }
    return titles


def build_summary(batch, core_sha256, mode, results):
    """Build the batch report summary; a structural row is never a pass."""
    counts = {"total": 0, "calibrated": 0, "structural": 0,
              "pass": 0, "violations": 0, "structural_only": 0}
    rows = []
    for result in results:
        status = result["bounds_status"]
        if status == "structural":
            label = "structural-only"
            counts["structural"] += 1
            counts["structural_only"] += 1
        else:
            label = result["result"]
            counts["calibrated"] += 1
            if label == "pass":
                counts["pass"] += 1
            elif label == "violations":
                counts["violations"] += 1
        counts["total"] += 1
        rows.append({"key": result["key"], "bounds_status": status,
                     "result": label, "violations": list(result["violations"])})
    return {"schema": SUMMARY_SCHEMA, "batch": batch["batch"],
            "core_sha256": core_sha256, "mode": mode,
            "titles": counts, "results": rows}
