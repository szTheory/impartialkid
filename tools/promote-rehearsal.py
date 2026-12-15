#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Rehearse promotion of a CI candidate archive without publishing anything.

A maintainer runs this from the checkout. It reads one finished CI run through
read-only `gh api` calls, proves every identity claim against values the
maintainer passes in, and only then stages the exact archive bytes with a
checksum file and a provenance record under an ignored `.local` directory.
It never rebuilds, tags, releases or uploads, and it is not part of the
candidate archive.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import importlib.util
import io
import json
import os
import re
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
import zipfile
import zlib
from dataclasses import dataclass
from pathlib import Path

sys.dont_write_bytecode = True

REPO = "szTheory/impartialkid"
GH_COMMAND = ["gh"]
CHECKOUT_ROOT = Path(__file__).resolve().parents[1]
STAGE_SUBDIR = ".local/retail-boot/promotion"
WORKFLOW_PATH = ".github/workflows/public-history.yml"
CALL_TIMEOUT = 120
CONTAINER_SLACK = 1024 * 1024
JSON_LIMIT = 4 * 1024 * 1024
SETUP_MODULE = "ik_promote_setup_tool"
SCHEMA = "impartialkid-promotion-rehearsal-v1"
ARCHIVE_STEM = re.compile(r"impartialkid-linux-x86_64-[0-9a-f]{12}-run[1-9][0-9]*-attempt[1-9][0-9]*")
ESCAPES = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]|[\x00-\x08\x0b-\x1f\x7f]")


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


class Refusal(Exception):
    """A named check failed; nothing is staged."""

    def __init__(self, check, message):
        super().__init__(f"{check}: {message}")
        self.check = check
        self.message = message


class StageFailed(Exception):
    """Writing the staging directory failed and was undone."""


def load_setup_tool():
    """Load the setup tool by path; its dataclasses need the module registered first."""
    path = Path(__file__).resolve().with_name("setup-steam-deck.py")
    spec = importlib.util.spec_from_file_location(SETUP_MODULE, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[SETUP_MODULE] = module
    spec.loader.exec_module(module)
    return module


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


def ident(value):
    """A run, attempt or artifact number as a digit string, or None."""
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        value = str(value)
    if isinstance(value, str) and re.fullmatch(r"[1-9][0-9]*", value):
        return value
    return None


# Read-only CI reader

def clean_text(data, limit=500):
    return ESCAPES.sub("", data.decode("utf-8", "replace")).strip()[:limit]


def run_gh(endpoint, limit):
    """Run one `gh api` GET and return stdout bytes, bounded by limit."""
    command = list(GH_COMMAND) + ["api", endpoint]
    environment = dict(os.environ, GH_PROMPT_DISABLED="1", GH_NO_UPDATE_NOTIFIER="1")
    with tempfile.TemporaryFile() as errors:
        try:
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL,
                                       stdout=subprocess.PIPE, stderr=errors, env=environment)
        except OSError as error:
            raise Refusal("ci-read", f"cannot run gh: {clean_text(str(error).encode())}")
        timed_out = []

        def expire():
            timed_out.append(True)
            process.kill()

        timer = threading.Timer(CALL_TIMEOUT, expire)
        timer.start()
        chunks = []
        total = 0
        overrun = False
        try:
            while True:
                chunk = process.stdout.read(65536)
                if not chunk:
                    break
                chunks.append(chunk)
                total += len(chunk)
                if total > limit:
                    overrun = True
                    process.kill()
                    break
        finally:
            timer.cancel()
            process.stdout.close()
            code = process.wait()
        errors.seek(0)
        detail = clean_text(errors.read(4096))
    if timed_out:
        raise Refusal("ci-read", f"gh did not answer within {CALL_TIMEOUT} seconds")
    if overrun:
        raise Refusal("download-size", f"the reply to {endpoint} is larger than {limit} bytes")
    if code != 0:
        raise Refusal("ci-read", f"gh failed for {endpoint}: {detail or 'exit ' + str(code)}")
    return b"".join(chunks)


def get_json(endpoint):
    raw = run_gh(endpoint, JSON_LIMIT)
    try:
        value = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError, RecursionError):
        raise Refusal("ci-read", f"the reply to {endpoint} is not JSON")
    if not isinstance(value, dict):
        raise Refusal("ci-read", f"the reply to {endpoint} is not a JSON object")
    return value


def artifact_endpoint(repo, artifact_id):
    return f"repos/{repo}/actions/artifacts/{artifact_id}"


def attempt_endpoint(repo, run_id, attempt):
    return f"repos/{repo}/actions/runs/{run_id}/attempts/{attempt}"


def read_facts(repo, expected):
    return {
        "artifact": get_json(artifact_endpoint(repo, expected.artifact_id)),
        "attempt": get_json(attempt_endpoint(repo, expected.run_id, expected.run_attempt)),
    }


def download_zip(repo, expected, limit):
    return run_gh(artifact_endpoint(repo, expected.artifact_id) + "/zip", limit)


# Pure verifier

@dataclass(frozen=True)
class Expected:
    artifact_id: int
    run_id: int
    run_attempt: int
    tag_target: str
    archive_sha256: str
    core_sha256: str
    container_sha256: str | None = None
    tag_input: str = ""


def _same(check, what, actual, wanted):
    if actual != wanted:
        raise Refusal(check, f"{what} is {actual!r}, expected {wanted!r}")


def check_artifact_id(expected, facts, zip_bytes, built, setup):
    _same("artifact-id", "the artifact record id", ident(facts["artifact"].get("id")),
          str(expected.artifact_id))


def check_zip_shape(expected, facts, zip_bytes, built, setup):
    try:
        with zipfile.ZipFile(io.BytesIO(zip_bytes)) as bundle:
            infos = bundle.infolist()
            if len(infos) != 1:
                raise Refusal("zip-shape", f"the download holds {len(infos)} members, expected 1")
            info = infos[0]
            mode = (info.external_attr >> 16) & 0xFFFF
            kind = stat.S_IFMT(mode)
            if info.is_dir() or (kind and kind != stat.S_IFREG):
                raise Refusal("zip-shape", "the download member is not a regular file")
            if info.flag_bits & 1:
                raise Refusal("zip-shape", "the download member is encrypted")
            if info.file_size > setup.ARCHIVE_LIMIT:
                raise Refusal("zip-shape", "the download member exceeds the archive size bound")
            with bundle.open(info) as source:
                data = source.read(info.file_size + 1)
            if len(data) != info.file_size:
                raise Refusal("zip-shape", "the download member is longer than it declares")
    except Refusal:
        raise
    except (zipfile.BadZipFile, EOFError, zlib.error, NotImplementedError, RuntimeError,
            OSError, ValueError) as error:
        raise Refusal("zip-shape", f"the download is not a readable ZIP: {error}")
    built["member_name"] = info.filename
    built["archive"] = data


def check_container_digest(expected, facts, zip_bytes, built, setup):
    recorded = facts["artifact"].get("digest")
    match = re.fullmatch(r"sha256:([0-9a-f]{64})", recorded) if isinstance(recorded, str) else None
    if not match:
        raise Refusal("container-digest", "the artifact record has no sha256 digest")
    actual = sha256_hex(zip_bytes)
    _same("container-digest", "the SHA-256 of the downloaded ZIP", actual, match[1])
    if expected.container_sha256 is not None:
        _same("container-digest", "the SHA-256 of the downloaded ZIP", actual,
              expected.container_sha256)
    built["container_sha256"] = actual


def check_archive_digest(expected, facts, zip_bytes, built, setup):
    actual = sha256_hex(built["archive"])
    _same("archive-digest", "the SHA-256 of the archive", actual, expected.archive_sha256)
    built["archive_sha256"] = actual


DECODE_ERRORS = (tarfile.TarError, OSError, EOFError, zlib.error, ValueError, RecursionError)


def check_archive_members(expected, facts, zip_bytes, built, setup):
    try:
        built["members"] = setup.read_members(built["archive"])
    except setup.Refusal as error:
        raise Refusal("archive-members", str(error))
    except DECODE_ERRORS as error:
        raise Refusal("archive-members", f"the archive cannot be decoded: {error}")


def check_manifest(expected, facts, zip_bytes, built, setup):
    members = built["members"]
    core_sha256 = sha256_hex(members["lib/impartialkid_libretro.so"])
    try:
        setup.check_manifest(members["manifest.json"], built["member_name"], core_sha256)
        built["manifest"] = json.loads(members["manifest.json"].decode("utf-8"))
    except setup.Refusal as error:
        raise Refusal("manifest", str(error))
    except DECODE_ERRORS as error:
        raise Refusal("manifest", f"the manifest cannot be decoded: {error}")
    built["core_sha256"] = core_sha256


def check_core_digest(expected, facts, zip_bytes, built, setup):
    _same("core-digest", "the SHA-256 of the core", built["core_sha256"], expected.core_sha256)


# Each entry: (name, needs_bytes, function). Metadata checks run before the download.
CHECKS = (
    ("artifact-id", False, check_artifact_id),
    ("zip-shape", True, check_zip_shape),
    ("container-digest", True, check_container_digest),
    ("archive-digest", True, check_archive_digest),
    ("archive-members", True, check_archive_members),
    ("manifest", True, check_manifest),
    ("core-digest", True, check_core_digest),
)


def build_record(expected, facts, built):
    attempt = facts["attempt"]
    artifact = facts["artifact"]
    return {
        "schema": SCHEMA,
        "rehearsal": True,
        "published": False,
        "repo": None,
        "workflow_name": attempt.get("name"),
        "workflow_path": attempt.get("path"),
        "event": attempt.get("event"),
        "run_id": str(expected.run_id),
        "run_attempt": str(expected.run_attempt),
        "head_sha": attempt.get("head_sha"),
        "head_branch": attempt.get("head_branch"),
        "artifact_id": str(expected.artifact_id),
        "artifact_name": artifact.get("name"),
        "container_sha256": built["container_sha256"],
        "archive_name": built["member_name"],
        "archive_sha256": built["archive_sha256"],
        "core_sha256": built["core_sha256"],
        "tag_input": expected.tag_input or expected.tag_target,
        "tag_target": expected.tag_target,
        "verified_at": None,
        "checks": [],
    }


def run_checks(expected, facts, zip_bytes, setup_tool, checks, built, passed, with_bytes):
    for name, needs_bytes, function in (checks if checks is not None else CHECKS):
        if needs_bytes and not with_bytes:
            continue
        function(expected, facts, zip_bytes, built, setup_tool)
        passed.append(name)


def verify(expected, facts, zip_bytes, setup_tool, checks=None, built=None):
    """Return the verified record. No network or filesystem access happens here.

    A caller that needs the verified archive bytes passes a dict as built."""
    built = {} if built is None else built
    passed = []
    run_checks(expected, facts, zip_bytes, setup_tool, checks, built, passed, True)
    record = build_record(expected, facts, built)
    record["checks"] = passed
    return record


def verify_facts(expected, facts, setup_tool, checks=None):
    """Run only the checks that need no downloaded bytes."""
    run_checks(expected, facts, None, setup_tool, checks, {}, [], False)


# Staging

def _write_new(path, data):
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0),
                         0o600)
    with os.fdopen(descriptor, "wb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())


def _sync_directory(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def stage(record, archive, stage_root):
    """Write archive, checksum and provenance into a new directory with one rename."""
    stem = record["archive_name"].removesuffix(".tar.gz")
    if not ARCHIVE_STEM.fullmatch(stem):
        raise StageFailed("the archive name is not a safe directory name")
    root = Path(stage_root)
    final = root / stem
    created = []
    partial = None
    try:
        missing = []
        probe = root
        while not probe.exists():
            missing.append(probe)
            probe = probe.parent
        for directory in reversed(missing):
            os.mkdir(directory, 0o700)
            created.append(directory)
        if final.exists() or final.is_symlink():
            raise Refusal("stage-exists", f"a staged directory already exists for {stem}")
        partial = root / (".partial-" + os.urandom(6).hex())
        os.mkdir(partial, 0o700)
        name = record["archive_name"]
        _write_new(partial / name, archive)
        sums = f"{record['archive_sha256']}  {name}\n".encode()
        _write_new(partial / "SHA256SUMS", sums)
        provenance = json.dumps(record, indent=2, sort_keys=True).encode() + b"\n"
        _write_new(partial / "provenance.json", provenance)
        _sync_directory(partial)
        os.rename(partial, final)
        partial = None
        _sync_directory(root)
    except BaseException as error:
        _undo(partial, created)
        if isinstance(error, (Refusal, KeyboardInterrupt)):
            raise
        raise StageFailed(f"staging failed and was undone: {error}") from error
    return final


def _undo(partial, created):
    try:
        if partial is not None and partial.is_dir():
            for entry in sorted(os.listdir(partial)):
                os.unlink(partial / entry)
            os.rmdir(partial)
        for directory in reversed(created):
            os.rmdir(directory)
    except OSError:
        pass


# Command line

def _shape(pattern, what):
    def parse(value):
        if not re.fullmatch(pattern, value):
            raise argparse.ArgumentTypeError(f"{what} has the wrong shape")
        return value
    return parse


def _repo(value):
    parts = value.split("/")
    if (len(parts) != 2 or any(not re.fullmatch(r"[A-Za-z0-9_.-]+", part) or part in (".", "..")
                               for part in parts)):
        raise argparse.ArgumentTypeError("the repository must look like OWNER/NAME")
    return value


def _tag_target(value):
    if re.fullmatch(r"[0-9a-f]{40}", value):
        return value
    raise argparse.ArgumentTypeError("the tag target must be a 40-digit lowercase commit")


def parser():
    ap = argparse.ArgumentParser(
        prog="promote-rehearsal.py",
        description="Verify and stage a CI candidate archive. Nothing is tagged, released or uploaded.")
    number = _shape(r"[1-9][0-9]*", "a number")
    sha = _shape(r"[0-9a-f]{64}", "a SHA-256")
    ap.add_argument("--artifact-id", type=number, required=True)
    ap.add_argument("--run-id", type=number, required=True)
    ap.add_argument("--run-attempt", type=number, required=True)
    ap.add_argument("--tag-target", type=_tag_target, required=True)
    ap.add_argument("--archive-sha256", type=sha, required=True)
    ap.add_argument("--core-sha256", type=sha, required=True)
    ap.add_argument("--container-sha256", type=sha)
    ap.add_argument("--repo", type=_repo)
    ap.add_argument("--stage-root")
    return ap


def main(argv=None):
    args = parser().parse_args(argv)
    repo = args.repo or REPO
    expected = Expected(int(args.artifact_id), int(args.run_id), int(args.run_attempt),
                        args.tag_target, args.archive_sha256, args.core_sha256,
                        args.container_sha256, args.tag_target)
    stage_root = Path(args.stage_root) if args.stage_root else CHECKOUT_ROOT / STAGE_SUBDIR
    try:
        setup = load_setup_tool()
        facts = read_facts(repo, expected)
        verify_facts(expected, facts, setup)
        zip_bytes = download_zip(repo, expected, setup.ARCHIVE_LIMIT + CONTAINER_SLACK)
        built = {}
        record = verify(expected, facts, zip_bytes, setup, built=built)
        record["repo"] = repo
        record["verified_at"] = utc_now()
        final = stage(record, built["archive"], stage_root)
    except Refusal as error:
        print(f"Refused: {error.check}: {error.message}. Nothing was staged.", file=sys.stderr)
        return 1
    except StageFailed as error:
        print(f"Failed: {error}. Nothing was staged.", file=sys.stderr)
        return 1
    print(f"Staged {final.name}")
    print(f"  archive SHA-256: {record['archive_sha256']}")
    print(f"  core SHA-256:    {record['core_sha256']}")
    print("No tag, release or upload was made.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
