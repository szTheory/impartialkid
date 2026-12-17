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
import dataclasses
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
import urllib.parse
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
    """Writing the staging directory failed. leftovers lists what the undo could not remove."""

    def __init__(self, message, leftovers=()):
        super().__init__(message)
        self.leftovers = tuple(leftovers)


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


def run_gh(endpoint, limit, flags=()):
    """Run one `gh api` GET and return stdout bytes, bounded by limit."""
    command = list(GH_COMMAND) + ["api"] + list(flags) + [endpoint]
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


def jobs_endpoint(repo, run_id, attempt):
    return attempt_endpoint(repo, run_id, attempt) + "/jobs?per_page=100"


def read_facts(repo, expected):
    return {
        "artifact": get_json(artifact_endpoint(repo, expected.artifact_id)),
        "attempt": get_json(attempt_endpoint(repo, expected.run_id, expected.run_attempt)),
        "jobs": get_json(jobs_endpoint(repo, expected.run_id, expected.run_attempt)),
    }


COMMIT_SHAPE = re.compile(r"[0-9a-f]{40}")
TAG_DEPTH = 5


def resolve_tag(repo, value):
    """A 40-digit commit is used as given; a tag name is resolved through the remote only."""
    if COMMIT_SHAPE.fullmatch(value):
        return value
    quoted = urllib.parse.quote(value, safe="/")
    try:
        reply = get_json(f"repos/{repo}/git/ref/tags/{quoted}")
    except Refusal as error:
        raise Refusal("tag-resolve", f"no tag named {value!r} could be read ({error.message}); "
                      "to rehearse a tag that does not exist yet, pass the intended target commit")
    for _ in range(TAG_DEPTH + 1):
        target = reply.get("object")
        if not isinstance(target, dict) or not isinstance(target.get("sha"), str):
            raise Refusal("tag-resolve", f"the tag {value!r} has no target object")
        sha = target["sha"]
        if not COMMIT_SHAPE.fullmatch(sha):
            raise Refusal("tag-resolve", f"the tag {value!r} points at a malformed object id")
        if target.get("type") == "commit":
            return sha
        if target.get("type") != "tag":
            raise Refusal("tag-resolve", f"the tag {value!r} points at a {target.get('type')!r}, "
                          "not a commit")
        reply = get_json(f"repos/{repo}/git/tags/{sha}")
    raise Refusal("tag-resolve", f"the tag {value!r} is nested deeper than {TAG_DEPTH} levels")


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


def _need(built, *keys):
    """The values an earlier check produced, or None when it did not run."""
    if any(key not in built for key in keys):
        return None
    return tuple(built[key] for key in keys)


def _lower(value):
    return value.lower() if isinstance(value, str) else value


def check_artifact_id(expected, facts, zip_bytes, built, setup):
    _same("artifact-id", "the artifact record id", ident(facts["artifact"].get("id")),
          str(expected.artifact_id))


def check_artifact_state(expected, facts, zip_bytes, built, setup):
    artifact = facts["artifact"]
    if artifact.get("expired") is not False:
        raise Refusal("artifact-state", "the artifact is expired or its state is unknown")
    recorded = artifact.get("digest")
    if not (isinstance(recorded, str) and re.fullmatch(r"sha256:[0-9a-f]{64}", recorded)):
        raise Refusal("artifact-state", "the artifact record has no sha256 digest")
    size = artifact.get("size_in_bytes")
    bound = setup.ARCHIVE_LIMIT + CONTAINER_SLACK
    if isinstance(size, bool) or not isinstance(size, int) or not 0 < size <= bound:
        raise Refusal("artifact-state", f"the artifact size {size!r} is outside 1..{bound}")


def check_artifact_run(expected, facts, zip_bytes, built, setup):
    run = facts["artifact"].get("workflow_run")
    if not isinstance(run, dict):
        raise Refusal("artifact-run", "the artifact record names no workflow run")
    _same("artifact-run", "the artifact's workflow run", ident(run.get("id")), str(expected.run_id))
    _same("artifact-run", "the run record id", ident(facts["attempt"].get("id")),
          str(expected.run_id))
    origin, head = run.get("repository_id"), run.get("head_repository_id")
    if origin is None or origin != head:
        raise Refusal("artifact-run", "the artifact was not built from this repository")


def check_artifact_head(expected, facts, zip_bytes, built, setup):
    run = facts["artifact"].get("workflow_run")
    _same("artifact-head", "the artifact's head commit", _lower(run.get("head_sha")),
          _lower(facts["attempt"].get("head_sha")))


def check_run_attempt(expected, facts, zip_bytes, built, setup):
    _same("run-attempt", "the run attempt", ident(facts["attempt"].get("run_attempt")),
          str(expected.run_attempt))


def check_run_conclusion(expected, facts, zip_bytes, built, setup):
    attempt = facts["attempt"]
    _same("run-conclusion", "the run status", attempt.get("status"), "completed")
    _same("run-conclusion", "the run conclusion", attempt.get("conclusion"), "success")
    _same("run-conclusion", "the run event", attempt.get("event"), "push")


CANDIDATE_JOBS = ("linux-candidate", "verify-linux-candidate")
# Windows runs in CI but does not block a release yet. Add "platform-windows" here
# and drop its continue-on-error when it does.
PLATFORM_JOBS = ("platform-macos",)
# The rc.2 candidate was built before the workflow had platform jobs.
PRE_PLATFORM_COMMITS = frozenset({"42670fa1c66ac66b3bfae839f61ddf5f4d2fccae"})


def check_run_jobs(expected, facts, zip_bytes, built, setup):
    jobs = facts.get("jobs", {}).get("jobs")
    if not isinstance(jobs, list):
        raise Refusal("run-jobs", "the job list of the run is missing")
    required = CANDIDATE_JOBS
    if facts.get("attempt", {}).get("head_sha") not in PRE_PLATFORM_COMMITS:
        required += PLATFORM_JOBS
    for name in required:
        found = [job for job in jobs if isinstance(job, dict) and job.get("name") == name]
        if len(found) != 1:
            raise Refusal("run-jobs", f"the run has {len(found)} jobs named {name}, expected 1")
        _same("run-jobs", f"the conclusion of {name}", found[0].get("conclusion"), "success")
        _same("run-jobs", f"the attempt of {name}", ident(found[0].get("run_attempt")),
              str(expected.run_attempt))


def check_workflow(expected, facts, zip_bytes, built, setup):
    _same("workflow", "the workflow path", facts["attempt"].get("path"), WORKFLOW_PATH)


def check_download_size(expected, facts, zip_bytes, built, setup):
    _same("download-size", "the downloaded length", len(zip_bytes),
          facts["artifact"].get("size_in_bytes"))


def check_zip_shape(expected, facts, zip_bytes, built, setup):
    problem = None
    try:
        with zipfile.ZipFile(io.BytesIO(zip_bytes)) as bundle:
            infos = bundle.infolist()
            if not infos:
                raise Refusal("zip-shape", "the download holds no members")
            if len(infos) != 1:
                problem = f"the download holds {len(infos)} members, expected 1"
            info = infos[0]
            kind = stat.S_IFMT((info.external_attr >> 16) & 0xFFFF)
            if info.is_dir() or (kind and kind != stat.S_IFREG):
                problem = problem or "the download member is not a regular file"
            elif info.flag_bits & 1:
                problem = problem or "the download member is encrypted"
            elif info.file_size > setup.ARCHIVE_LIMIT:
                problem = problem or "the download member exceeds the archive size bound"
            else:
                with bundle.open(info) as source:
                    data = source.read(info.file_size + 1)
                if len(data) != info.file_size:
                    problem = problem or "the download member is longer than it declares"
                else:
                    built["member_name"] = info.filename
                    built["archive"] = data
    except Refusal:
        raise
    except (zipfile.BadZipFile, EOFError, zlib.error, NotImplementedError, RuntimeError,
            OSError, ValueError) as error:
        raise Refusal("zip-shape", f"the download is not a readable ZIP: {error}")
    if problem is None:
        wanted = f"{facts['artifact'].get('name')}.tar.gz"
        if info.filename != wanted:
            problem = f"the download member is named {info.filename!r}, expected {wanted!r}"
    if problem:
        raise Refusal("zip-shape", problem)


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
    if _need(built, "archive") is None:
        return
    actual = sha256_hex(built["archive"])
    _same("archive-digest", "the SHA-256 of the archive", actual, expected.archive_sha256)
    built["archive_sha256"] = actual


DECODE_ERRORS = (tarfile.TarError, OSError, EOFError, zlib.error, ValueError, RecursionError)


def check_archive_members(expected, facts, zip_bytes, built, setup):
    if _need(built, "archive") is None:
        return
    try:
        built["members"] = setup.read_members(built["archive"])
    except setup.Refusal as error:
        raise Refusal("archive-members", str(error))
    except DECODE_ERRORS as error:
        raise Refusal("archive-members", f"the archive cannot be decoded: {error}")


def check_manifest(expected, facts, zip_bytes, built, setup):
    if _need(built, "members", "member_name") is None:
        return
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
    if _need(built, "core_sha256") is None:
        return
    _same("core-digest", "the SHA-256 of the core", built["core_sha256"], expected.core_sha256)


def check_manifest_workflow(expected, facts, zip_bytes, built, setup):
    if _need(built, "manifest") is None:
        return
    _same("manifest-workflow", "the manifest workflow", built["manifest"].get("workflow"),
          facts["attempt"].get("name"))


def check_manifest_commit(expected, facts, zip_bytes, built, setup):
    if _need(built, "manifest") is None:
        return
    _same("manifest-commit", "the manifest source commit",
          _lower(built["manifest"].get("source_commit")), _lower(facts["attempt"].get("head_sha")))


def check_tag_target(expected, facts, zip_bytes, built, setup):
    if _need(built, "manifest") is None:
        return
    _same("tag-target", "the tag target", expected.tag_target,
          _lower(built["manifest"].get("source_commit")))
    _same("tag-target", "the tag target", expected.tag_target,
          _lower(facts["attempt"].get("head_sha")))


def check_manifest_run(expected, facts, zip_bytes, built, setup):
    if _need(built, "manifest") is None:
        return
    _same("manifest-run", "the manifest run id", ident(built["manifest"].get("run_id")),
          str(expected.run_id))


def check_manifest_attempt(expected, facts, zip_bytes, built, setup):
    if _need(built, "manifest") is None:
        return
    _same("manifest-attempt", "the manifest run attempt",
          ident(built["manifest"].get("run_attempt")), str(expected.run_attempt))


def check_manifest_artifact(expected, facts, zip_bytes, built, setup):
    if _need(built, "manifest", "member_name") is None:
        return
    manifest = built["manifest"]
    _same("manifest-artifact", "the manifest artifact name", manifest.get("artifact_name"),
          facts["artifact"].get("name"))
    _same("manifest-artifact", "the manifest archive name", manifest.get("archive_name"),
          built["member_name"])


# Each entry: (name, needs_bytes, function). Metadata checks run before the download.
CHECKS = (
    ("artifact-id", False, check_artifact_id),
    ("artifact-state", False, check_artifact_state),
    ("artifact-run", False, check_artifact_run),
    ("artifact-head", False, check_artifact_head),
    ("run-attempt", False, check_run_attempt),
    ("run-conclusion", False, check_run_conclusion),
    ("run-jobs", False, check_run_jobs),
    ("workflow", False, check_workflow),
    ("download-size", True, check_download_size),
    ("container-digest", True, check_container_digest),
    ("zip-shape", True, check_zip_shape),
    ("archive-digest", True, check_archive_digest),
    ("archive-members", True, check_archive_members),
    ("manifest", True, check_manifest),
    ("core-digest", True, check_core_digest),
    ("manifest-workflow", True, check_manifest_workflow),
    ("manifest-commit", True, check_manifest_commit),
    ("tag-target", True, check_tag_target),
    ("manifest-run", True, check_manifest_run),
    ("manifest-attempt", True, check_manifest_attempt),
    ("manifest-artifact", True, check_manifest_artifact),
)

# Checks that necessarily compare the same values trip together on one changed fact,
# so a mutation test disables them as a unit. A check in no group is its own group.
CHECK_GROUPS = {
    "commit-identity": ("manifest-commit", "tag-target"),
    "artifact-name": ("zip-shape", "manifest-artifact"),
}

# Values the real checks must have produced before a record is built.
REQUIRED_BUILT = ("archive", "member_name", "container_sha256", "archive_sha256", "core_sha256",
                  "manifest")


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
        "container_sha256": built.get("container_sha256"),
        "archive_name": built.get("member_name"),
        "archive_sha256": built.get("archive_sha256"),
        "core_sha256": built.get("core_sha256"),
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
    if checks is None:
        missing = [key for key in REQUIRED_BUILT if key not in built]
        if missing:
            raise Refusal("internal", f"checks did not produce {', '.join(missing)}")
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


def planned_files(record, archive):
    """The three files a staged directory holds, as bytes."""
    name = record["archive_name"]
    return {
        name: archive,
        "SHA256SUMS": f"{record['archive_sha256']}  {name}\n".encode(),
        "provenance.json": json.dumps(record, indent=2, sort_keys=True).encode() + b"\n",
    }


def _read_existing(path, limit):
    descriptor = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    with os.fdopen(descriptor, "rb") as stream:
        return stream.read(limit + 1)


def same_staging(final, record, archive):
    """True when the directory at final already holds exactly what this run would write."""
    if final.is_symlink() or not final.is_dir():
        return False
    planned = planned_files(record, archive)
    try:
        if sorted(os.listdir(final)) != sorted(planned):
            return False
        for name, data in planned.items():
            path = final / name
            if path.is_symlink() or not path.is_file():
                return False
            found = _read_existing(path, len(data))
            if name == "provenance.json":
                old, new = json.loads(found.decode("utf-8")), json.loads(data.decode("utf-8"))
                old.pop("verified_at", None)
                new.pop("verified_at", None)
                if old != new:
                    return False
            elif found != data:
                return False
    except (OSError, ValueError):
        return False
    return True


def stage(record, archive, stage_root):
    """Write archive, checksum and provenance into a new directory with one rename.

    Returns (directory, written); written is False when an identical directory exists."""
    stem = record["archive_name"].removesuffix(".tar.gz")
    if not ARCHIVE_STEM.fullmatch(stem):
        raise StageFailed("the archive name is not a safe directory name")
    root = Path(stage_root)
    final = root / stem
    if final.exists() or final.is_symlink():
        if same_staging(final, record, archive):
            return final, False
        raise Refusal("stage-exists", f"{stem} is already staged with different content")
    _sweep_partials(root)
    created = []
    partial = claimed = None
    try:
        missing = []
        probe = root
        while not probe.exists():
            missing.append(probe)
            probe = probe.parent
        for directory in reversed(missing):
            os.mkdir(directory, 0o700)
            created.append(directory)
        partial = root / (".partial-" + os.urandom(6).hex())
        os.mkdir(partial, 0o700)
        for name, data in planned_files(record, archive).items():
            _write_new(partial / name, data)
        _sync_directory(partial)
        # mkdir claims the name atomically; rename then only ever replaces our own empty
        # directory, never one another run created, because rename refuses a non-empty target
        # and mkdir refuses an existing one.
        try:
            os.mkdir(final, 0o700)
        except FileExistsError:
            raise Refusal("stage-exists", f"{stem} appeared while it was being staged") from None
        claimed = final
        os.rename(partial, final)
        partial = claimed = None
    except BaseException as error:
        leftovers = _undo(partial, created, claimed)
        if isinstance(error, Refusal) and not leftovers:
            raise
        if isinstance(error, KeyboardInterrupt):
            if leftovers:
                print(_leftover_text(leftovers), file=sys.stderr)
            raise
        if leftovers:
            raise StageFailed(f"staging failed ({error}) and could not be fully undone",
                              leftovers) from error
        raise StageFailed(f"staging failed and was undone: {error}") from error
    # The directory is in place. A sync failure is no reason to remove correct data.
    try:
        _sync_directory(root)
    except OSError as error:
        print(f"Warning: {stem} was written but its parent directory could not be synced: "
              f"{error.strerror or error}", file=sys.stderr)
    return final, True


def check_stage_root(value):
    """Resolve the staging directory and refuse anything outside an ignored .local tree."""
    root = Path(os.path.abspath(CHECKOUT_ROOT))
    local = root / ".local"
    candidate = Path(os.path.abspath(root / value)) if value else root / STAGE_SUBDIR
    if candidate.parts[:len(local.parts)] != local.parts or candidate == local:
        raise Refusal("stage-root", "the staging directory must lie inside the checkout's .local")
    here = root
    for part in candidate.parts[len(root.parts):]:
        here = here / part
        try:
            mode = os.lstat(here).st_mode
        except FileNotFoundError:
            break
        except OSError as error:
            raise Refusal("stage-root", "the staging path cannot be inspected: "
                          f"{error.strerror or 'an OS error'}") from None
        if stat.S_ISLNK(mode):
            raise Refusal("stage-root", "the staging path passes through a symbolic link")
        if not stat.S_ISDIR(mode):
            raise Refusal("stage-root", "the staging path is not a directory")
    return candidate


def _remove_flat(directory):
    """Remove a directory of plain files; return [directory] when anything stayed behind."""
    try:
        if not stat.S_ISDIR(os.lstat(directory).st_mode):
            return [directory]
        entries = sorted(os.listdir(directory))
    except FileNotFoundError:
        return []
    except OSError:
        return [directory]
    stuck = False
    for entry in entries:
        try:
            os.unlink(directory / entry)
        except FileNotFoundError:
            pass
        except OSError:
            stuck = True
    try:
        os.rmdir(directory)
    except FileNotFoundError:
        pass
    except OSError:
        stuck = True
    return [directory] if stuck else []


def _undo(partial, created, claimed=None):
    """Remove what a failed stage created; return the paths that could not be removed."""
    left = _remove_flat(partial) if partial is not None else []
    if claimed is not None:
        try:
            os.rmdir(claimed)
        except FileNotFoundError:
            pass
        except OSError:
            left.append(claimed)
    for directory in reversed(created):
        try:
            os.rmdir(directory)
        except FileNotFoundError:
            pass
        except OSError:
            left.append(directory)
    return left


def _leftover_text(leftovers):
    shown = ", ".join(os.path.relpath(path, CHECKOUT_ROOT) for path in leftovers)
    return f"Leftover from the failed staging; remove by hand: {shown}"


PARTIAL_NAME = re.compile(r"\.partial-[0-9a-f]{12}")


def _sweep_partials(root):
    """Remove .partial-* directories a killed run left in root; warn about any that stay."""
    try:
        names = sorted(os.listdir(root))
    except OSError:
        return
    for name in names:
        if PARTIAL_NAME.fullmatch(name):
            stuck = _remove_flat(root / name)
            if stuck:
                print("Warning: " + _leftover_text(stuck), file=sys.stderr)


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
    if (re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._/-]{0,127}", value) and ".." not in value
            and "//" not in value and not value.endswith(("/", ".lock"))):
        return value
    raise argparse.ArgumentTypeError("the tag target must be a 40-digit commit or a tag name")


def parser():
    ap = argparse.ArgumentParser(
        prog="promote-rehearsal.py",
        description="Verify and stage a CI candidate archive. Nothing is tagged, released or uploaded.")
    number = _shape(r"[1-9][0-9]*", "a number")
    sha = _shape(r"[0-9a-f]{64}", "a SHA-256")
    ap.add_argument("--artifact-id", type=number)
    ap.add_argument("--run-id", type=number)
    ap.add_argument("--run-attempt", type=number)
    ap.add_argument("--tag-target", type=_tag_target)
    ap.add_argument("--archive-sha256", type=sha)
    ap.add_argument("--core-sha256", type=sha)
    ap.add_argument("--container-sha256", type=sha)
    ap.add_argument("--repo", type=_repo)
    ap.add_argument("--stage-root")
    ap.add_argument("--describe-run", type=number, metavar="RUN_ID",
                    help="print the values of a finished run for copying; verifies nothing")
    return ap


REHEARSAL_FLAGS = ("artifact_id", "run_id", "run_attempt", "tag_target", "archive_sha256",
                   "core_sha256")
EXCLUSIVE_FLAGS = REHEARSAL_FLAGS + ("container_sha256", "stage_root")


def parse_arguments(argv):
    ap = parser()
    args = ap.parse_args(argv)
    if args.describe_run is not None:
        used = [name for name in EXCLUSIVE_FLAGS if getattr(args, name) is not None]
        if used:
            ap.error("--describe-run cannot be combined with rehearsal flags: "
                     + ", ".join("--" + name.replace("_", "-") for name in used))
    else:
        missing = [name for name in REHEARSAL_FLAGS if getattr(args, name) is None]
        if missing:
            ap.error("missing " + ", ".join("--" + name.replace("_", "-") for name in missing))
    return args


# The read-only describe helper: values for the maintainer to copy, never used to verify.

LOG_LIMIT = 16 * 1024 * 1024
LOG_STAMP = re.compile(r"^\d{4}-\d{2}-\d{2}T[0-9:.]+Z ")
VERIFY_JOB = "verify-linux-candidate"


def log_values(text, label):
    """Every value printed for label as a full line, from log text with escapes removed."""
    pattern = re.compile(rf"^\s*{re.escape(label)}:\s*(\S.*?)\s*$")
    found = set()
    for line in text.splitlines():
        match = pattern.match(LOG_STAMP.sub("", line))
        if match:
            found.add(match[1])
    return found


def one_value(values, label, shape):
    if len(values) != 1:
        raise Refusal("describe-run", f"the verifier log has {len(values)} distinct values for "
                      f"{label}, expected exactly 1")
    (value,) = values
    if not re.fullmatch(shape, value):
        raise Refusal("describe-run", f"the verifier log value for {label} is malformed")
    return value


def describe_run(repo, run_id):
    run = get_json(f"repos/{repo}/actions/runs/{run_id}")
    if ident(run.get("id")) != run_id:
        raise Refusal("describe-run", "the run record does not carry the requested run id")
    for key, wanted in (("status", "completed"), ("conclusion", "success"), ("event", "push")):
        if run.get(key) != wanted:
            raise Refusal("describe-run", f"the run {key} is {run.get(key)!r}, expected {wanted!r}")
    head, attempt = run.get("head_sha"), ident(run.get("run_attempt"))
    if not (isinstance(head, str) and COMMIT_SHAPE.fullmatch(head)) or attempt is None:
        raise Refusal("describe-run", "the run record lacks a head commit or attempt")
    listing = get_json(f"repos/{repo}/actions/runs/{run_id}/artifacts")
    items = listing.get("artifacts")
    live = [item for item in items if isinstance(item, dict) and item.get("expired") is False] \
        if isinstance(items, list) else []
    if len(live) != 1:
        raise Refusal("describe-run", f"the run has {len(live)} unexpired artifacts, expected 1")
    artifact = live[0]
    recorded = artifact.get("digest")
    match = re.fullmatch(r"sha256:([0-9a-f]{64})", recorded) if isinstance(recorded, str) else None
    artifact_id = ident(artifact.get("id"))
    if not match or artifact_id is None:
        raise Refusal("describe-run", "the artifact record lacks an id or sha256 digest")
    jobs = get_json(jobs_endpoint(repo, run_id, attempt)).get("jobs")
    verifiers = [job for job in jobs if isinstance(job, dict) and job.get("name") == VERIFY_JOB] \
        if isinstance(jobs, list) else []
    job_id = ident(verifiers[0].get("id")) if len(verifiers) == 1 else None
    if job_id is None:
        raise Refusal("describe-run", f"the run has no single {VERIFY_JOB} job to read")
    raw = run_gh(f"repos/{repo}/actions/jobs/{job_id}/logs", LOG_LIMIT, ("--allow-escape-sequences",))
    text = ESCAPES.sub("", raw.decode("utf-8", "replace"))
    archive = one_value(log_values(text, "EXPECTED_ARCHIVE_SHA256"), "EXPECTED_ARCHIVE_SHA256",
                        r"[0-9a-f]{64}")
    core = one_value(log_values(text, "EXPECTED_CORE_SHA256"), "EXPECTED_CORE_SHA256",
                     r"[0-9a-f]{64}")
    seen = {m[1] for line in text.splitlines()
            for m in [re.fullmatch(r"SHA256 digest of downloaded artifact is ([0-9a-f]{64})",
                                   LOG_STAMP.sub("", line).strip())] if m}
    if seen and seen != {match[1]}:
        raise Refusal("describe-run", "the verifier log and the artifact record disagree "
                      "about the container digest")
    return [
        f"--artifact-id {artifact_id}",
        f"--run-id {run_id}",
        f"--run-attempt {attempt}",
        f"--tag-target {head}",
        f"--archive-sha256 {archive}",
        f"--core-sha256 {core}",
        f"--container-sha256 {match[1]}",
    ]


def main(argv=None):
    args = parse_arguments(argv)
    repo = args.repo or REPO
    if args.describe_run is not None:
        try:
            lines = describe_run(repo, args.describe_run)
        except Refusal as error:
            print(f"Refused: {error.check}: {error.message}.", file=sys.stderr)
            return 1
        print("\n".join(lines))
        print("These values come from the producer's own job log and the run record; "
              "they verify nothing by themselves. Nothing was written.")
        return 0
    expected = Expected(int(args.artifact_id), int(args.run_id), int(args.run_attempt),
                        args.tag_target, args.archive_sha256, args.core_sha256,
                        args.container_sha256, args.tag_target)
    try:
        stage_root = check_stage_root(args.stage_root)
        setup = load_setup_tool()
        facts = read_facts(repo, expected)
        verify_facts(expected, facts, setup)
        expected = dataclasses.replace(expected, tag_target=resolve_tag(repo, args.tag_target))
        zip_bytes = download_zip(repo, expected, setup.ARCHIVE_LIMIT + CONTAINER_SLACK)
        built = {}
        record = verify(expected, facts, zip_bytes, setup, built=built)
        record["repo"] = repo
        record["verified_at"] = utc_now()
        final, written = stage(record, built["archive"], stage_root)
    except Refusal as error:
        print(f"Refused: {error.check}: {error.message}. Nothing was staged.", file=sys.stderr)
        return 1
    except StageFailed as error:
        if error.leftovers:
            print(f"Failed: {error}.", file=sys.stderr)
            print(_leftover_text(error.leftovers) + ".", file=sys.stderr)
        else:
            print(f"Failed: {error}. Nothing was staged.", file=sys.stderr)
        return 1
    print(f"Staged {final.name}" if written else f"{final.name} is already staged; nothing was written")
    print(f"  archive SHA-256: {record['archive_sha256']}")
    print(f"  core SHA-256:    {record['core_sha256']}")
    print("No tag, release or upload was made.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
