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
OWNER_SCHEMA = "impartialkid-owner-batch-v1"
MAX_MANIFEST_BYTES = 1024 * 1024
MAX_TITLES = 64
MAX_OBSERVED_CHARS = 500
MAX_ROUTE_CHARS = 200
MIN_FRAMES, MAX_FRAMES = 1, 600
PANEL_START = 0x08
PRESS_HOLD_FRAMES = 20
CART_BASE = 0x0800
KEY_PATTERN = re.compile(r"[a-z0-9-]+")
BATCH_PATTERN = re.compile(r"[a-z0-9-]+")
CRC_PATTERN = re.compile(r"[0-9a-f]{8}")
ADDRESS_PATTERN = re.compile(r"[0-9a-f]{4}")
SHA256_PATTERN = re.compile(r"[0-9a-f]{64}")
COMMIT_PATTERN = re.compile(r"[0-9a-f]{40}")
DATE_PATTERN = re.compile(r"\d{4}-\d{2}-\d{2}")
DRIVE_PATTERN = re.compile(r"[A-Za-z]:")
DRIVE_PATH_PATTERN = re.compile(r"(?:^|[\s(\"'])[A-Za-z]:[\\/]")
ABSOLUTE_PATH_PATTERN = re.compile(r"(?:^|\s)/(?:[A-Za-z0-9._-]+/)+")
# Assembled from parts so the public-tree private-path scan stays clean.
PRIVATE_MARKERS = ("/" + "Users/", "/" + "home/")
STATUSES = ("calibrated", "structural")
SOURCES = ("observed", "recorded-evidence")
CATEGORIES = ("two_player", "panel_key")
OWNER_STATUSES = ("pending", "complete")
OWNER_RESULTS = ("verified", "failed", "not_reached")
BUILD_FIELDS = ("core_sha256", "archive_sha256", "source_commit")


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
    try:
        with path.open("rb") as source:
            raw = source.read(MAX_MANIFEST_BYTES + 1)
    except OSError as error:
        raise Refusal(
            f"{path}: {label} cannot be read ({error.strerror or error})") from error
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
    # A structural row is an observation. Only its status and frame budget are
    # meaningful; the projection replaces every calibrated bound below.
    if status == "structural":
        return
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
    if bounds["response_required"] and hold == 0:
        raise Refusal(f"{key}: a response-required row needs a non-zero press_hold")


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
    if key == "summary":
        raise Refusal(f"{key}: title key summary is reserved for the batch summary report")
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
    if not isinstance(categories, list):
        raise Refusal(f"{key}: categories must be a list of unique values")
    for category in categories:
        if not isinstance(category, str):
            raise Refusal(f"{key}: each category must be a string")
    if len(set(categories)) != len(categories):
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
    if not isinstance(batch, str) or not BATCH_PATTERN.fullmatch(batch):
        raise Refusal(f"{path}: batch must match [a-z0-9-]+")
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


def _refuse_private_strings(value, label):
    """Refuse a private path, a drive path or a backslash path in any string."""
    if isinstance(value, str):
        for marker in PRIVATE_MARKERS:
            if marker in value:
                raise Refusal(f"{label}: owner results must not contain a private path")
        if "\\" in value:
            raise Refusal(f"{label}: owner results must not contain a backslash path")
        if DRIVE_PATH_PATTERN.search(value):
            raise Refusal(f"{label}: owner results must not contain a drive-letter path")
    elif isinstance(value, dict):
        for item in value.values():
            _refuse_private_strings(item, label)
    elif isinstance(value, list):
        for item in value:
            _refuse_private_strings(item, label)


def _looks_like_path(text):
    """True when an observation reads as a file path rather than a result."""
    stripped = text.strip()
    if stripped.startswith(("/", "\\", "~")):
        return True
    if "\\" in text or DRIVE_PATH_PATTERN.search(text):
        return True
    return bool(ABSOLUTE_PATH_PATTERN.search(text))


def _generic_route(text):
    """A generic host route names a route, not an owner, host or path."""
    if not isinstance(text, str) or not text.strip() or len(text) > MAX_ROUTE_CHARS:
        return False
    if any(character in text for character in "\r\n\t"):
        return False
    if "~" in text or "@" in text:
        return False
    for marker in PRIVATE_MARKERS:
        if marker in text:
            return False
    if "\\" in text or DRIVE_PATH_PATTERN.search(text):
        return False
    return any(character.isalpha() for character in text)


def _validate_owner_build(build):
    if not isinstance(build, dict):
        raise Refusal("owner build: a complete owner file needs a build object")
    for name in build:
        if name not in BUILD_FIELDS:
            raise Refusal(f"owner build: unknown field {name!r}")
    digest = build.get("core_sha256")
    if not isinstance(digest, str) or not SHA256_PATTERN.fullmatch(digest):
        raise Refusal("owner build: core_sha256 must be a 64-digit lowercase SHA-256")
    archive = build.get("archive_sha256")
    if archive is not None and (
            not isinstance(archive, str) or not SHA256_PATTERN.fullmatch(archive)):
        raise Refusal("owner build: archive_sha256 must be a 64-digit lowercase SHA-256")
    commit = build.get("source_commit")
    if commit is not None and (
            not isinstance(commit, str) or not COMMIT_PATTERN.fullmatch(commit)):
        raise Refusal("owner build: source_commit must be a 40-digit lowercase commit")
    _refuse_private_strings(build, "owner build")


def _validate_owner_run(key, run, build_digest):
    date = run.get("date")
    if not isinstance(date, str) or not DATE_PATTERN.fullmatch(date):
        raise Refusal(f"{key}: owner run date must be an ISO date")
    digest = run.get("build_digest")
    if not isinstance(digest, str) or not SHA256_PATTERN.fullmatch(digest):
        raise Refusal(f"{key}: owner run build_digest must be a 64-digit lowercase SHA-256")
    if digest != build_digest:
        raise Refusal(
            f"{key}: owner run build_digest does not match the owner build core_sha256")
    if not _generic_route(run.get("host_route")):
        raise Refusal(f"{key}: owner run host_route must be a generic, non-empty description")
    result = run.get("result")
    if result not in OWNER_RESULTS:
        raise Refusal(f"{key}: owner run result must be verified, failed or not_reached")
    reached = run.get("checkpoint_reached")
    if not isinstance(reached, bool):
        raise Refusal(f"{key}: owner run checkpoint_reached must be a boolean")
    # A verified result is a claim that the checkpoint was reached. Refuse the
    # contradiction rather than let it count as owner-verified.
    if result == "verified" and reached is not True:
        raise Refusal(f"{key}: a verified run must have checkpoint_reached true")
    if result == "not_reached" and reached is not False:
        raise Refusal(f"{key}: a not_reached run must have checkpoint_reached false")
    observed = run.get("observed")
    if not isinstance(observed, str) or not observed.strip() or len(observed) > MAX_OBSERVED_CHARS:
        raise Refusal(
            f"{key}: owner run observed must be a non-empty string of at most "
            f"{MAX_OBSERVED_CHARS} characters")
    _refuse_private_strings(run, key)
    if _looks_like_path(observed):
        raise Refusal(f"{key}: owner run observed must be a short result, not a file path")


def load_owner(path):
    """Read and bound an owner-results file without trusting its content."""
    raw = _read_bounded(path, "owner results")
    try:
        document = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise Refusal(f"{path}: malformed JSON ({error})") from error
    if not isinstance(document, dict):
        raise Refusal(f"{path}: owner results root is not an object")
    return document


def validate_owner(document, batch):
    """Validate an owner-results file against the manifest it replays.

    A pending file names no build, route or run. A complete file needs one run
    per manifest title, each with a build digest, a generic host route, an ISO
    date, a result and a short observation. Every refusal names the run key.
    """
    if not isinstance(document, dict):
        raise Refusal("owner: owner results root is not an object")
    if document.get("schema") != OWNER_SCHEMA:
        raise Refusal(f"owner: schema is not {OWNER_SCHEMA}")
    batch_id = document.get("batch")
    if not isinstance(batch_id, str) or not batch_id.strip():
        raise Refusal("owner: batch must be a non-empty string")
    if batch_id != batch.get("batch"):
        raise Refusal(
            f"owner: batch {batch_id!r} does not match the manifest batch "
            f"{batch.get('batch')!r}")
    status = document.get("status")
    if status not in OWNER_STATUSES:
        raise Refusal("owner: status must be pending or complete")
    if status == "pending":
        if document.get("build") is not None:
            raise Refusal("owner: a pending owner file must not name a build")
        if document.get("host_route") is not None:
            raise Refusal("owner: a pending owner file must not name a host route")
        if document.get("runs") != []:
            raise Refusal("owner: a pending owner file must have no runs")
        _refuse_private_strings(document, "owner")
        return document
    _validate_owner_build(document.get("build"))
    build_digest = document["build"]["core_sha256"]
    if not _generic_route(document.get("host_route")):
        raise Refusal("owner: host_route must be a generic, non-empty description")
    expected = {row["key"] for row in batch["titles"]}
    runs = document.get("runs")
    if not isinstance(runs, list):
        raise Refusal("owner: runs must be a list")
    seen = set()
    for index, run in enumerate(runs):
        if not isinstance(run, dict):
            raise Refusal(f"owner: runs[{index}] is not an object")
        key = run.get("key")
        if not isinstance(key, str) or not key.strip():
            raise Refusal(f"owner: runs[{index}] has no key")
        if key not in expected:
            raise Refusal(f"{key}: owner run is not a manifest title")
        if key in seen:
            raise Refusal(f"{key}: duplicate owner run")
        seen.add(key)
        _validate_owner_run(key, run, build_digest)
    for key in sorted(expected - seen):
        raise Refusal(f"{key}: a complete owner file needs one run per manifest title")
    return document


def compute_claims(catalog, batch, owner):
    """Return the separate evidence counts and the per-title rows.

    Admitted, boot-checked, structural-only and owner-verified are different
    claims. There is deliberately no blended supported, playable or work total.
    Only a run whose result is ``verified`` and whose checkpoint was reached
    counts as owner-verified.
    """
    entries = catalog.get("entries") if isinstance(catalog, dict) else None
    if not isinstance(entries, list):
        raise Refusal("catalog: entries must be a list")
    admitted_count = 0
    admitted_names = set()
    for entry in entries:
        if not isinstance(entry, dict):
            raise Refusal("catalog: entry is not an object")
        if entry.get("admitted") is True:
            admitted_count += 1
            name = entry.get("name")
            if isinstance(name, str):
                admitted_names.add(name)
    titles = batch.get("titles") if isinstance(batch, dict) else None
    if not isinstance(titles, list):
        raise Refusal("manifest: titles must be a list")
    runs = owner.get("runs") if isinstance(owner, dict) else None
    if runs is None:
        runs = []
    if not isinstance(runs, list):
        raise Refusal("owner: runs must be a list")
    owner_verified_count = 0
    verified_keys = set()
    for run in runs:
        if not isinstance(run, dict):
            raise Refusal("owner: run is not an object")
        # A verified result only counts when the run also records that its
        # checkpoint was reached. validate_owner refuses the contradiction, and
        # this guard keeps a caller that skips validation from counting it.
        if run.get("result") == "verified" and run.get("checkpoint_reached") is True:
            owner_verified_count += 1
            key = run.get("key")
            if isinstance(key, str):
                verified_keys.add(key)
    build = owner.get("build") if isinstance(owner, dict) else None
    build_digest = None
    if isinstance(build, dict):
        digest = build.get("core_sha256")
        if isinstance(digest, str):
            build_digest = digest
    boot_checked_count = 0
    structural_count = 0
    rows = []
    for title in titles:
        if not isinstance(title, dict):
            raise Refusal("manifest: title row is not an object")
        key = title.get("key")
        bounds = title.get("bounds")
        status = bounds.get("status") if isinstance(bounds, dict) else None
        if status == "calibrated":
            boot_checked_count += 1
        elif status == "structural":
            structural_count += 1
        else:
            raise Refusal(f"{key}: unknown bounds status")
        identity = title.get("identity")
        if not isinstance(identity, dict):
            raise Refusal(f"{key}: identity must be an object")
        rows.append({
            "key": key,
            "label": title.get("label"),
            "size": identity.get("size"),
            "crc32": identity.get("crc32"),
            "admitted": title.get("catalog") in admitted_names,
            "boot_checked": status == "calibrated",
            "owner_verified": key in verified_keys,
        })
    return {
        "admitted_count": admitted_count,
        "boot_checked_count": boot_checked_count,
        "structural_count": structural_count,
        "owner_verified_count": owner_verified_count,
        "build_digest": build_digest,
        "rows": rows,
    }
