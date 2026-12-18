#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Promotion rehearsal tests on generated candidates and a fake gh."""

import ast
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import pathlib
import re
import stat
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from unittest import mock

sys.dont_write_bytecode = True

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL_PATH = ROOT / "tools" / "promote-rehearsal.py"
SETUP_PATH = ROOT / "tools" / "setup-steam-deck.py"
TEMPLATE_PATH = ROOT / "docs" / "es-de-channelf.xml"
WORKFLOW_PATH = ROOT / ".github" / "workflows" / "public-history.yml"


def load_tool(path):
    spec = importlib.util.spec_from_file_location("ik_promote", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules["ik_promote"] = module
    spec.loader.exec_module(module)
    return module


tool = load_tool(TOOL_PATH)

REPO = "example/candidate"
ARCHIVE_ROOT = "impartialkid-linux-x86_64"
RUN_ID = "7001"
ATTEMPT = "2"
ARTIFACT_ID = "9100"
HEAD = "c" * 12 + "0123456789abcdef0123456789ab"
CORE = b"\x7fELF generated stand-in core\n" * 32
WORKFLOW_NAME = "Public history"
WORKFLOW_FILE = ".github/workflows/public-history.yml"


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def archive_name(commit=HEAD, run=RUN_ID, attempt=ATTEMPT):
    return f"{ARCHIVE_ROOT}-{commit[:12]}-run{run}-attempt{attempt}.tar.gz"


def make_tarball(*, core=CORE, manifest_edit=None, replace_members=None, extra_members=(),
                 member_types=None, name=None, commit=HEAD, run=RUN_ID, attempt=ATTEMPT,
                 modes=None, pax=(), truncate=None):
    """A valid eight-member candidate unless a keyword asks for damage."""
    name = name or archive_name(commit, run, attempt)
    members = {
        "LICENSE": b"license\n",
        "THIRD-PARTY-NOTICES/libretro.h": b"/* notice */\n",
        "docs/channel-f-ntsc.md": b"notes\n",
        "docs/es-de-channelf.xml": TEMPLATE_PATH.read_bytes(),
        "docs/steam-deck.md": b"guide\n",
        "lib/impartialkid_libretro.info": (ROOT / "impartialkid_libretro.info").read_bytes(),
        "lib/impartialkid_libretro.so": core,
        "tools/setup-steam-deck.py": SETUP_PATH.read_bytes(),
    }
    manifest = {
        "schema": "impartialkid-linux-candidate-v1",
        "source_commit": commit,
        "workflow": WORKFLOW_NAME,
        "run_id": run,
        "run_attempt": attempt,
        "archive_name": name,
        "artifact_name": name.removesuffix(".tar.gz"),
        "runner": {"image": "ubuntu-22.04", "machine": "x86_64",
                   "distribution": "Ubuntu 22.04.5 LTS", "architecture": "X64"},
        "core": {"path": "lib/impartialkid_libretro.so", "sha256": sha256(core)},
    }
    if manifest_edit:
        manifest_edit(manifest)
    members["manifest.json"] = json.dumps(manifest).encode()
    for member, data in (replace_members or {}).items():
        if data is None:
            del members[member]
        else:
            members[member] = data
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz") as bundle:
        entries = [(f"{ARCHIVE_ROOT}/{member}", data) for member, data in members.items()]
        for member, data in entries + list(extra_members):
            info = tarfile.TarInfo(member)
            short = member.removeprefix(ARCHIVE_ROOT + "/")
            if modes and short in modes:
                info.mode = modes[short]
            if pax and short in pax:
                info.pax_headers = {"comment": "x"}
                info.type = tarfile.REGTYPE
            kind = (member_types or {}).get(short)
            if kind is None:
                info.size = len(data)
                bundle.addfile(info, io.BytesIO(data))
            else:
                info.type = kind
                info.linkname = "LICENSE"
                bundle.addfile(info)
    data = buffer.getvalue()
    return (data if truncate is None else data[:truncate]), name


def make_zip(member_name, data, *, extra=(), directory=False, encrypted=False):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", zipfile.ZIP_STORED) as bundle:
        info = zipfile.ZipInfo(member_name)
        info.compress_type = zipfile.ZIP_STORED
        if directory:
            bundle.writestr(zipfile.ZipInfo(member_name + "/"), b"")
        else:
            bundle.writestr(info, data)
        for other, body in extra:
            bundle.writestr(zipfile.ZipInfo(other), body)
    data = buffer.getvalue()
    if encrypted:
        for signature, offset in ((b"PK\x03\x04", 6), (b"PK\x01\x02", 8)):
            at = data.index(signature) + offset
            flags = int.from_bytes(data[at:at + 2], "little") | 1
            data = data[:at] + flags.to_bytes(2, "little") + data[at + 2:]
    return data


def artifact_record(artifact_id, name, zip_bytes, head, run, *, size=None, digest=True):
    return {
        "id": int(artifact_id),
        "node_id": "A_node",
        "name": name,
        "size_in_bytes": len(zip_bytes) if size is None else size,
        "url": f"https://api.invalid/repos/{REPO}/actions/artifacts/{artifact_id}",
        "archive_download_url": f"https://api.invalid/repos/{REPO}/actions/artifacts/{artifact_id}/zip",
        "expired": False,
        "digest": ("sha256:" + sha256(zip_bytes)) if digest is True else digest,
        "created_at": "2026-01-01T00:00:00Z",
        "expires_at": "2026-02-01T00:00:00Z",
        "workflow_run": {"id": int(run), "repository_id": 11, "head_repository_id": 11,
                         "head_branch": "work", "head_sha": head},
    }


def attempt_record(run, attempt, head):
    return {"run_attempt": int(attempt), "name": WORKFLOW_NAME, "path": WORKFLOW_FILE,
            "event": "push", "status": "completed", "conclusion": "success",
            "head_sha": head, "head_branch": "work", "id": int(run)}


def jobs_record(attempt):
    jobs = [{"name": name, "conclusion": "success", "status": "completed",
             "run_attempt": int(attempt), "head_sha": HEAD}
            for name in ("public-build", "private-paths", "linux-candidate",
                         "verify-linux-candidate", "platform-macos", "platform-windows")]
    return {"total_count": len(jobs), "jobs": jobs}


class Truth:
    """One consistent set of generated CI facts, with every expectation derived by hashlib."""

    def __init__(self, *, candidate=None, zip_edit=None, artifact_edit=None, attempt_edit=None,
                 jobs_edit=None, tag_input=None):
        self.tarball, self.name = make_tarball(**(candidate or {}))
        self.stem = self.name.removesuffix(".tar.gz")
        self.zip = make_zip(self.name, self.tarball)
        if zip_edit:
            self.zip = zip_edit(self)
        self.artifact = artifact_record(ARTIFACT_ID, self.stem, self.zip, HEAD, RUN_ID)
        self.attempt = attempt_record(RUN_ID, ATTEMPT, HEAD)
        self.jobs = jobs_record(ATTEMPT)
        if artifact_edit:
            artifact_edit(self.artifact)
        if attempt_edit:
            attempt_edit(self.attempt)
        if jobs_edit:
            jobs_edit(self.jobs)
        self.tag_input = tag_input or HEAD
        self.core_sha = sha256(CORE)

    def zip_base(self):
        return make_zip(self.name, self.tarball)

    def flag_values(self):
        return {
            "artifact-id": ARTIFACT_ID, "run-id": RUN_ID, "run-attempt": ATTEMPT,
            "tag-target": self.tag_input,
            "archive-sha256": sha256(self.tarball), "core-sha256": self.core_sha,
            "container-sha256": sha256(self.zip), "repo": REPO,
        }

    def expected(self, **flags):
        values = {**self.flag_values(), **flags}
        return tool.Expected(int(values["artifact-id"]), int(values["run-id"]),
                             int(values["run-attempt"]), values["tag-target"],
                             values["archive-sha256"], values["core-sha256"],
                             values["container-sha256"], values["tag-target"])

    def facts(self):
        return {"artifact": json.loads(json.dumps(self.artifact)),
                "attempt": json.loads(json.dumps(self.attempt)),
                "jobs": json.loads(json.dumps(self.jobs))}

    def routes(self):
        base = f"repos/{REPO}/actions"
        return {
            f"{base}/artifacts/{ARTIFACT_ID}": {"json": self.artifact},
            f"{base}/runs/{RUN_ID}/attempts/{ATTEMPT}": {"json": self.attempt},
            f"{base}/runs/{RUN_ID}/attempts/{ATTEMPT}/jobs?per_page=100": {"json": self.jobs},
            f"{base}/artifacts/{ARTIFACT_ID}/zip": {"hex": self.zip.hex()},
        }


FAKE_GH = """#!{python}
import json, os, sys, time
directory = os.environ["IK_FAKE_DIR"]
with open(os.path.join(directory, "calls.log"), "a", encoding="utf-8") as log:
    log.write(json.dumps(sys.argv[1:]) + "\\n")
with open(os.path.join(directory, "routes.json"), encoding="utf-8") as handle:
    routes = json.load(handle)
endpoint = sys.argv[-1]
route = routes.get(endpoint)
if route is None:
    sys.stdout.write(json.dumps({{"message": "Not Found", "status": "404"}}))
    sys.stderr.write("gh: Not Found (HTTP 404)\\n")
    sys.exit(1)
if route.get("hang"):
    time.sleep(60)
if route.get("flood"):
    sys.stdout.buffer.write(b"x" * route["flood"])
    sys.exit(0)
if "stderr" in route:
    sys.stderr.write(route["stderr"])
if "json" in route:
    sys.stdout.write(json.dumps(route["json"]))
elif "text" in route:
    sys.stdout.write(route["text"])
elif "hex" in route:
    sys.stdout.buffer.write(bytes.fromhex(route["hex"]))
sys.exit(route.get("exit", 0))
"""

CALLS = []


class Env:
    """A temporary checkout with .local, a fake gh and a stage root."""

    def __init__(self):
        self.stack = contextlib.ExitStack()

    def __enter__(self):
        scratch = self.stack.enter_context(tempfile.TemporaryDirectory())
        self.scratch = pathlib.Path(os.path.realpath(scratch))
        self.checkout = self.scratch / "checkout"
        self.stage_root = self.checkout / ".local" / "stage"
        self.stage_root.mkdir(parents=True)
        self.fixtures = self.scratch / "fixtures"
        self.fixtures.mkdir()
        self.gh = self.scratch / "bin" / "gh"
        self.gh.parent.mkdir()
        self.gh.write_text(FAKE_GH.format(python=sys.executable), encoding="utf-8")
        self.gh.chmod(0o755)
        self.stack.enter_context(mock.patch.dict(os.environ, {"IK_FAKE_DIR": str(self.fixtures)}))
        return self

    def __exit__(self, *exc):
        self.collect()
        return self.stack.__exit__(*exc)

    def collect(self):
        log = self.fixtures / "calls.log"
        if log.exists():
            CALLS.extend(json.loads(line) for line in log.read_text().splitlines() if line)
            log.unlink()

    def serve(self, truth, edit=None):
        routes = truth.routes()
        if edit:
            edit(routes)
        (self.fixtures / "routes.json").write_text(json.dumps(routes), encoding="utf-8")

    def argv(self, truth, **overrides):
        values = truth.flag_values()
        values["stage-root"] = str(self.stage_root)
        values.update(overrides)
        out = []
        for key, value in values.items():
            if value is not None:
                out += [f"--{key}", value]
        return out

    def run(self, truth, argv=None, *, edit=None, now="2026-01-01T00:00:00Z", **overrides):
        self.serve(truth, edit)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(tool, "GH_COMMAND", [str(self.gh)]), \
                mock.patch.object(tool, "CHECKOUT_ROOT", self.checkout), \
                mock.patch.object(tool, "utc_now", return_value=now), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                code = tool.main(self.argv(truth, **overrides) if argv is None else argv)
            except SystemExit as exit_:
                code = exit_.code
        self.collect()
        return code, out.getvalue(), err.getvalue()


def snapshot(root, directory_times=False):
    """Every entry with type, mode, content digest and mtime; directory mtimes on request."""
    result = {}
    for directory, names, files in os.walk(root):
        for name in names + files:
            path = pathlib.Path(directory) / name
            info = path.lstat()
            body = sha256(path.read_bytes()) if stat.S_ISREG(info.st_mode) else ""
            result[path.relative_to(root).as_posix()] = (stat.S_IFMT(info.st_mode),
                                                         stat.S_IMODE(info.st_mode), body,
                                                         info.st_mtime_ns
                                                         if directory_times or not stat.S_ISDIR(info.st_mode)
                                                         else None)
    return result


def flip_hex(value):
    return value[:-1] + ("0" if value[-1] != "0" else "1")


class RehearsalTracerTests(unittest.TestCase):
    def test_consistent_candidate_stages_the_exact_bytes(self):
        truth = Truth()
        with Env() as env:
            code, out, err = env.run(truth)
            self.assertEqual((code, err), (0, ""))
            final = env.stage_root / truth.stem
            self.assertEqual(sorted(path.name for path in final.iterdir()),
                             sorted([truth.name, "SHA256SUMS", "provenance.json"]))
            self.assertEqual((final / truth.name).read_bytes(), truth.tarball)
            self.assertEqual((final / "SHA256SUMS").read_text(),
                             f"{hashlib.sha256(truth.tarball).hexdigest()}  {truth.name}\n")
            record = json.loads((final / "provenance.json").read_text())
            self.assertIs(record["rehearsal"], True)
            self.assertIs(record["published"], False)
            self.assertEqual(record["run_id"], RUN_ID)
            self.assertEqual(record["run_attempt"], ATTEMPT)
            self.assertEqual(record["head_sha"], HEAD)
            self.assertEqual(record["artifact_id"], ARTIFACT_ID)
            self.assertEqual(record["container_sha256"], hashlib.sha256(truth.zip).hexdigest())
            self.assertEqual(record["archive_sha256"], hashlib.sha256(truth.tarball).hexdigest())
            self.assertEqual(record["core_sha256"], hashlib.sha256(CORE).hexdigest())
            self.assertEqual(record["tag_target"], HEAD)
            self.assertIn("No tag, release or upload was made.", out)

    def test_wrong_archive_digest_refuses_and_stages_nothing(self):
        truth = Truth()
        with Env() as env:
            before = snapshot(env.stage_root)
            code, out, err = env.run(truth, **{"archive-sha256": flip_hex(sha256(truth.tarball))})
            self.assertEqual(code, 1)
            self.assertIn("archive-digest", err)
            self.assertEqual(snapshot(env.stage_root), before)
            self.assertEqual(list(env.stage_root.iterdir()), [])

    def test_name_rule_matches_the_workflow(self):
        text = WORKFLOW_PATH.read_text(encoding="utf-8")
        rule = re.search(r'archive_name="([^"]+)"', text)[1]
        built = (rule.replace("$sha_short", HEAD[:12]).replace("$SOURCE_RUN_ID", RUN_ID)
                 .replace("$SOURCE_RUN_ATTEMPT", ATTEMPT))
        self.assertEqual(built, archive_name())

    def test_required_job_names_are_workflow_job_ids(self):
        text = WORKFLOW_PATH.read_text(encoding="utf-8")
        jobs = set(re.findall(r"(?m)^  ([A-Za-z0-9_-]+):$", text.split("\njobs:\n")[1]))
        self.assertLessEqual(set(tool.CANDIDATE_JOBS + tool.PLATFORM_JOBS) | {"gate"}, jobs)

    def test_only_the_listed_commit_may_lack_platform_jobs(self):
        def facts(head):
            jobs = [job for job in jobs_record(ATTEMPT)["jobs"]
                    if job["name"] not in tool.PLATFORM_JOBS]
            return {"attempt": {"head_sha": head}, "jobs": {"jobs": jobs}}
        expected = Truth().expected()
        (exempt,) = tool.PRE_PLATFORM_COMMITS
        tool.check_run_jobs(expected, facts(exempt), None, None, None)
        with self.assertRaises(tool.Refusal):
            tool.check_run_jobs(expected, facts(HEAD), None, None, None)

    def test_windows_failure_does_not_block_a_release_yet(self):
        jobs = [dict(job, conclusion="failure") if job["name"] == "platform-windows" else job
                for job in jobs_record(ATTEMPT)["jobs"]]
        facts = {"attempt": {"head_sha": HEAD}, "jobs": {"jobs": jobs}}
        tool.check_run_jobs(Truth().expected(), facts, None, None, None)

    def test_fake_gh_subprocess_through_path_lookup(self):
        truth = Truth()
        with Env() as env:
            env.serve(truth)
            tools = env.checkout / "tools"
            tools.mkdir()
            for path in (TOOL_PATH, SETUP_PATH):
                (tools / path.name).write_bytes(path.read_bytes())
            environment = dict(os.environ, PATH=str(env.gh.parent) + os.pathsep + os.environ["PATH"])
            done = subprocess.run(
                [sys.executable, "-B", str(tools / TOOL_PATH.name)] + env.argv(truth),
                capture_output=True, text=True, env=environment, timeout=60)
            env.collect()
            self.assertEqual((done.returncode, done.stderr), (0, ""))
            self.assertEqual((env.stage_root / truth.stem / truth.name).read_bytes(), truth.tarball)
        self.assertTrue(CALLS)
        for call in CALLS:
            self.assertEqual(call[0], "api")

    def test_tool_imports_only_the_standard_library(self):
        tree = ast.parse(TOOL_PATH.read_text(encoding="utf-8"))
        names = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                names.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.level == 0:
                names.add(node.module.split(".")[0])
        self.assertTrue(names)
        self.assertLessEqual(names, set(sys.stdlib_module_names))


FRESH = """
import importlib.util, sys
path = sys.argv[1]
spec = importlib.util.spec_from_file_location("fresh_promote", path)
module = importlib.util.module_from_spec(spec)
sys.modules["fresh_promote"] = module
spec.loader.exec_module(module)
setup = module.load_setup_tool()
candidate = setup.Candidate(b"core", "0" * 64, b"info", b"template")
assert candidate.core == b"core"
"""

FRESH_TEST_MODULE = """
import importlib.util, sys
spec = importlib.util.spec_from_file_location("fresh_tests", sys.argv[1])
module = importlib.util.module_from_spec(spec)
sys.modules["fresh_tests"] = module
spec.loader.exec_module(module)
assert module.tool.load_setup_tool().ARCHIVE_LIMIT > 0
"""


def registration_precedes_execution(source, function_name):
    """True when the sys.modules assignment comes before exec_module in the function."""
    tree = ast.parse(source)
    function = next(node for node in ast.walk(tree)
                    if isinstance(node, ast.FunctionDef) and node.name == function_name)
    registered, executed = [], []
    for node in ast.walk(function):
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if (isinstance(target, ast.Subscript) and isinstance(target.value, ast.Attribute)
                        and target.value.attr == "modules"):
                    registered.append(node.lineno)
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
                and node.func.attr == "exec_module"):
            executed.append(node.lineno)
    return bool(registered) and bool(executed) and min(registered) < min(executed)


class SetupToolLoadTests(unittest.TestCase):
    def run_fresh(self, code, path):
        return subprocess.run([sys.executable, "-B", "-c", code, str(path)],
                              capture_output=True, text=True, timeout=60)

    def test_fresh_interpreter_loads_the_setup_tool_and_builds_a_dataclass(self):
        done = self.run_fresh(FRESH, TOOL_PATH)
        self.assertEqual((done.returncode, done.stderr), (0, ""))

    def test_registration_precedes_execution_in_the_tool_loader(self):
        self.assertTrue(registration_precedes_execution(
            TOOL_PATH.read_text(encoding="utf-8"), "load_setup_tool"))

    def test_the_ordering_check_notices_a_swapped_loader(self):
        swapped = ("import sys\n"
                   "def load_setup_tool():\n"
                   "    spec.loader.exec_module(module)\n"
                   "    sys.modules['x'] = module\n")
        self.assertFalse(registration_precedes_execution(swapped, "load_setup_tool"))

    def test_the_test_module_loader_registers_before_executing(self):
        self.assertTrue(registration_precedes_execution(
            pathlib.Path(__file__).read_text(encoding="utf-8"), "load_tool"))

    def test_the_test_module_loads_in_a_fresh_interpreter(self):
        done = self.run_fresh(FRESH_TEST_MODULE, pathlib.Path(__file__).resolve())
        self.assertEqual((done.returncode, done.stderr), (0, ""))


def patch_declared_size(zip_bytes, size):
    """Rewrite the uncompressed size in the central directory entry."""
    at = zip_bytes.rindex(b"PK\x01\x02") + 24
    return zip_bytes[:at] + size.to_bytes(4, "little") + zip_bytes[at + 4:]


def set_key(key, value):
    def edit(record):
        record[key] = value
    return edit


def set_run(key, value):
    def edit(record):
        record["workflow_run"][key] = value
    return edit


def job_edit(action, name="linux-candidate"):
    def edit(record):
        jobs = record["jobs"]
        target = next(job for job in jobs if job["name"] == name)
        if action == "missing":
            jobs.remove(target)
        elif action == "duplicate":
            jobs.append(dict(target))
        elif action == "failed":
            target["conclusion"] = "failure"
        elif action == "skipped":
            target["conclusion"] = "skipped"
        elif action == "other-attempt":
            target["run_attempt"] = 1
    return edit


OTHER = "d" * 40
LIMIT = tool.load_setup_tool().ARCHIVE_LIMIT


class Case:
    def __init__(self, label, unit, truth=None, flags=None):
        self.label, self.unit, self.truth, self.flags = label, unit, truth or {}, flags or {}

    def build(self):
        truth = Truth(**self.truth)
        flags = {key: (value(truth) if callable(value) else value)
                 for key, value in self.flags.items()}
        return truth, flags


def member_case(label, **candidate):
    return Case(label, "archive-members", {"candidate": candidate})


CASES = [
    Case("artifact id differs", "artifact-id", {"artifact_edit": set_key("id", 9101)}),
    Case("artifact expired", "artifact-state", {"artifact_edit": set_key("expired", True)}),
    Case("digest missing", "artifact-state", {"artifact_edit": set_key("digest", None)}),
    Case("digest without prefix", "artifact-state",
         {"artifact_edit": set_key("digest", "f" * 64)}),
    Case("digest malformed", "artifact-state",
         {"artifact_edit": set_key("digest", "sha256:abc")}),
    Case("size zero", "artifact-state", {"artifact_edit": set_key("size_in_bytes", 0)}),
    Case("size over bound", "artifact-state",
         {"artifact_edit": set_key("size_in_bytes", LIMIT + 2 * 1024 * 1024)}),
    Case("artifact run differs", "artifact-run", {"artifact_edit": set_run("id", 7002)}),
    Case("artifact is from a fork", "artifact-run",
         {"artifact_edit": set_run("head_repository_id", 12)}),
    Case("artifact head differs", "artifact-head", {"artifact_edit": set_run("head_sha", OTHER)}),
    Case("attempt head differs from artifact head", "artifact-head",
         {"attempt_edit": set_key("head_sha", OTHER)}),
    Case("attempt number differs", "run-attempt", {"attempt_edit": set_key("run_attempt", 3)}),
    Case("run not completed", "run-conclusion",
         {"attempt_edit": set_key("status", "in_progress")}),
    Case("run failed", "run-conclusion", {"attempt_edit": set_key("conclusion", "failure")}),
    Case("run event is not push", "run-conclusion",
         {"attempt_edit": set_key("event", "workflow_dispatch")}),
    Case("workflow path differs", "workflow",
         {"attempt_edit": set_key("path", ".github/workflows/other.yml")}),
    Case("producer job missing", "run-jobs", {"jobs_edit": job_edit("missing")}),
    Case("producer job duplicated", "run-jobs", {"jobs_edit": job_edit("duplicate")}),
    Case("producer job failed", "run-jobs", {"jobs_edit": job_edit("failed")}),
    Case("producer job from another attempt", "run-jobs", {"jobs_edit": job_edit("other-attempt")}),
    *(Case(f"{name} {action}", "run-jobs", {"jobs_edit": job_edit(action, name)})
      for name in ("platform-macos",)
      for action in ("missing", "skipped", "failed")),
    Case("archive digest flag differs", "archive-digest",
         flags={"archive-sha256": lambda t: flip_hex(sha256(t.tarball))}),
    Case("core digest flag differs", "core-digest",
         flags={"core-sha256": lambda t: flip_hex(t.core_sha)}),
    Case("container digest flag differs", "container-digest",
         flags={"container-sha256": lambda t: flip_hex(sha256(t.zip))}),
    Case("recorded container digest differs", "container-digest",
         {"artifact_edit": lambda record: record.update(
             digest="sha256:" + flip_hex(record["digest"][7:]))}),
    Case("downloaded length differs from the record", "download-size",
         {"artifact_edit": lambda record: record.update(
             size_in_bytes=record["size_in_bytes"] + 10)}),
    Case("zip with two members", "artifact-name",
         {"zip_edit": lambda t: make_zip(t.name, t.tarball, extra=[("more", b"x")])}),
    Case("zip with a directory member", "artifact-name",
         {"zip_edit": lambda t: make_zip(t.name, t.tarball, directory=True)}),
    Case("zip member has the wrong name", "artifact-name",
         {"zip_edit": lambda t: make_zip("other.tar.gz", t.tarball)}),
    Case("zip member is encrypted", "artifact-name",
         {"zip_edit": lambda t: make_zip(t.name, t.tarball, encrypted=True)}),
    Case("zip member is longer than declared", "artifact-name",
         {"zip_edit": lambda t: patch_declared_size(t.zip_base(), len(t.tarball) - 1)}),
    Case("zip member declares an oversize file", "artifact-name",
         {"zip_edit": lambda t: patch_declared_size(t.zip_base(), LIMIT + 1)}),
    member_case("extra member", extra_members=[(f"{ARCHIVE_ROOT}/extra", b"x")]),
    member_case("missing member", replace_members={"LICENSE": None}),
    member_case("link member", member_types={"LICENSE": tarfile.SYMTYPE}),
    member_case("pax header", pax={"LICENSE"}),
    member_case("setuid mode", modes={"LICENSE": 0o4755}),
    member_case("oversize member", replace_members={"LICENSE": b"x" * (1024 * 1024 + 1)}),
    member_case("duplicate member", extra_members=[(f"{ARCHIVE_ROOT}/LICENSE", b"x")]),
    member_case("truncated gzip", truncate=-1500),
    Case("manifest names another core digest", "manifest",
         {"candidate": {"manifest_edit": lambda m: m["core"].update(sha256="0" * 64)}}),
    Case("manifest names another artifact", "manifest",
         {"candidate": {"manifest_edit": set_key("artifact_name", "elsewhere")}}),
    Case("manifest workflow differs", "manifest-workflow",
         {"candidate": {"manifest_edit": set_key("workflow", "Other workflow")}}),
    Case("manifest source commit differs from the run head", "commit-identity",
         {"candidate": {"commit": "e" * 12 + "0123456789abcdef0123456789ab"}}),
    Case("tag target differs", "tag-target", flags={"tag-target": OTHER}),
    Case("manifest run differs", "manifest-run", {"candidate": {"run": "7002"}}),
    Case("manifest attempt differs", "manifest-attempt", {"candidate": {"attempt": "3"}}),
    Case("artifact name differs", "artifact-name",
         {"artifact_edit": set_key("name", "impartialkid-linux-x86_64-other")}),
]


def refused_check(error_text):
    match = re.match(r"Refused: ([a-z-]+):", error_text)
    return match[1] if match else None


def unit_members(unit):
    return tool.CHECK_GROUPS.get(unit, (unit,))


def units():
    grouped = {name for names in tool.CHECK_GROUPS.values() for name in names}
    return list(tool.CHECK_GROUPS) + [name for name, _, _ in tool.CHECKS if name not in grouped]


class RefusalTests(unittest.TestCase):
    def test_every_case_refuses_by_name_and_changes_nothing(self):
        for case in CASES:
            with self.subTest(case.label), Env() as env:
                truth, flags = case.build()
                before = snapshot(env.stage_root)
                code, out, err = env.run(truth, **flags)
                self.assertEqual(code, 1, (out, err))
                self.assertIn(refused_check(err), unit_members(case.unit), err)
                self.assertEqual(snapshot(env.stage_root), before)

    def test_every_case_also_refuses_in_the_pure_verifier(self):
        setup = tool.load_setup_tool()
        for case in CASES:
            with self.subTest(case.label):
                truth, flags = case.build()
                with self.assertRaises(tool.Refusal) as caught:
                    tool.verify(truth.expected(**flags), truth.facts(), truth.zip, setup)
                self.assertIn(caught.exception.check, unit_members(case.unit))

    def test_metadata_refusals_never_request_the_zip(self):
        metadata = {name for name, needs_bytes, _ in tool.CHECKS if not needs_bytes}
        cases = [case for case in CASES if case.unit in metadata]
        self.assertTrue(cases)
        for case in cases:
            with self.subTest(case.label), Env() as env:
                truth, flags = case.build()
                start = len(CALLS)
                code, out, err = env.run(truth, **flags)
                self.assertEqual(code, 1, (out, err))
                requested = [call[-1] for call in CALLS[start:]]
                self.assertTrue(requested)
                self.assertFalse([item for item in requested if item.endswith("/zip")], requested)

    def test_the_cheap_byte_checks_run_before_the_zip_is_opened(self):
        names = [name for name, _, _ in tool.CHECKS]
        self.assertEqual(names.index("download-size") + 1, names.index("container-digest"))
        self.assertEqual(names.index("container-digest") + 1, names.index("zip-shape"))
        truth = Truth(zip_edit=lambda t: make_zip(t.name, t.tarball, extra=[("more", b"x")]))
        flags = {"container-sha256": flip_hex(sha256(truth.zip))}
        with Env() as env:
            code, out, err = env.run(truth, **flags)
        self.assertEqual((code, refused_check(err)), (1, "container-digest"), err)
        with self.assertRaises(tool.Refusal) as caught:
            tool.verify(truth.expected(**flags), truth.facts(), truth.zip, tool.load_setup_tool())
        self.assertEqual(caught.exception.check, "container-digest")

    def test_usage_errors_exit_two_before_any_gh_call(self):
        bad = [
            {"artifact-id": "abc"}, {"artifact-id": "0"}, {"run-id": "0x1"}, {"run-attempt": "0"},
            {"archive-sha256": "a" * 63}, {"core-sha256": "A" * 64},
            {"container-sha256": "g" * 64}, {"run-id": None}, {"archive-sha256": None},
            {"repo": "one/two/three"}, {"repo": "../x"}, {"tag-target": "-bad"},
            {"tag-target": "a..b"}, {"tag-target": "a b"}, {"tag-target": "x.lock"},
        ]
        for overrides in bad:
            with self.subTest(overrides), Env() as env:
                truth = Truth()
                code, out, err = env.run(truth, **overrides)
                self.assertEqual(code, 2, err)
                self.assertFalse((env.fixtures / "calls.log").exists())
                self.assertEqual(list(env.stage_root.iterdir()), [])


def tag_route(sha, kind="commit"):
    return {"json": {"ref": "refs/tags/x", "object": {"type": kind, "sha": sha}}}


class TagTests(unittest.TestCase):
    def rehearse(self, name, routes):
        truth = Truth(tag_input=name)
        with Env() as env:
            before = snapshot(env.stage_root)
            code, out, err = env.run(truth, edit=lambda table: table.update(routes))
            return code, err, env, truth, before

    def test_lightweight_tag_resolves_through_the_remote(self):
        code, err, env, truth, _ = self.rehearse(
            "v1.0", {f"repos/{REPO}/git/ref/tags/v1.0": tag_route(HEAD)})
        self.assertEqual((code, err), (0, ""))

    def test_tag_name_is_recorded_beside_the_commit(self):
        truth = Truth(tag_input="v1.0")
        with Env() as env:
            code, _, _ = env.run(truth, edit=lambda t: t.update(
                {f"repos/{REPO}/git/ref/tags/v1.0": tag_route(HEAD)}))
            record = json.loads((env.stage_root / truth.stem / "provenance.json").read_text())
            self.assertEqual((record["tag_input"], record["tag_target"]), ("v1.0", HEAD))

    def test_annotated_tag_is_dereferenced(self):
        object_id = "1" * 40
        code, err, *_ = self.rehearse("v1.0", {
            f"repos/{REPO}/git/ref/tags/v1.0": tag_route(object_id, "tag"),
            f"repos/{REPO}/git/tags/{object_id}": tag_route(HEAD)})
        self.assertEqual((code, err), (0, ""))

    def test_annotated_chain_deeper_than_the_bound_refuses(self):
        ids = [format(index + 1, "x") * 40 for index in range(8)]
        routes = {f"repos/{REPO}/git/ref/tags/v1.0": tag_route(ids[0], "tag")}
        for here, there in zip(ids, ids[1:]):
            routes[f"repos/{REPO}/git/tags/{here}"] = tag_route(there, "tag")
        code, err, env, truth, before = self.rehearse("v1.0", routes)
        self.assertEqual((code, refused_check(err)), (1, "tag-resolve"))
        self.assertEqual(snapshot(env.stage_root), before)

    def test_missing_tag_tells_the_maintainer_to_pass_the_commit(self):
        code, err, *_ = self.rehearse("v9.9", {})
        self.assertEqual((code, refused_check(err)), (1, "tag-resolve"))
        self.assertIn("intended target commit", err)

    def test_tag_naming_a_tree_or_blob_refuses(self):
        for kind in ("tree", "blob"):
            with self.subTest(kind):
                code, err, *_ = self.rehearse(
                    "v1.0", {f"repos/{REPO}/git/ref/tags/v1.0": tag_route(HEAD, kind)})
                self.assertEqual((code, refused_check(err)), (1, "tag-resolve"))

    def test_branch_of_the_same_name_is_not_a_tag(self):
        code, err, *_ = self.rehearse(
            "v1.0", {f"repos/{REPO}/git/ref/heads/v1.0": tag_route(HEAD)})
        self.assertEqual((code, refused_check(err)), (1, "tag-resolve"))

    def test_tag_pointing_at_another_commit_refuses(self):
        code, err, env, truth, before = self.rehearse(
            "v1.0", {f"repos/{REPO}/git/ref/tags/v1.0": tag_route(OTHER)})
        self.assertEqual((code, refused_check(err)), (1, "tag-target"))
        self.assertEqual(snapshot(env.stage_root), before)

    def test_literal_commit_rehearses_a_tag_that_does_not_exist(self):
        truth = Truth()
        start = len(CALLS)
        with Env() as env:
            code, _, _ = env.run(truth)
        self.assertEqual(code, 0)
        endpoints = [call[-1] for call in CALLS[start:]]
        self.assertTrue(endpoints)
        self.assertFalse([point for point in endpoints if "/git/" in point])


class GhFailureTests(unittest.TestCase):
    def refuse(self, edit, expect, patches=()):
        truth = Truth()
        with Env() as env, contextlib.ExitStack() as stack:
            for target, name, value in patches:
                stack.enter_context(mock.patch.object(target, name, value))
            before = snapshot(env.stage_root)
            code, out, err = env.run(truth, edit=edit)
            self.assertEqual(code, 1, err)
            self.assertIn(refused_check(err), expect, err)
            self.assertEqual(snapshot(env.stage_root), before)

    def route(self, key):
        return f"repos/{REPO}/actions/{key}"

    def test_nonzero_exit(self):
        self.refuse(lambda r: r.update({self.route(f"artifacts/{ARTIFACT_ID}"):
                                        {"exit": 4, "stderr": "\x1b[31mboom\x1b[0m\n"}}),
                    ("ci-read",))

    def test_missing_attempt_is_a_404(self):
        self.refuse(lambda r: r.pop(self.route(f"runs/{RUN_ID}/attempts/{ATTEMPT}")), ("ci-read",))

    def test_malformed_json(self):
        self.refuse(lambda r: r.update({self.route(f"artifacts/{ARTIFACT_ID}"):
                                        {"text": "{not json"}}), ("ci-read",))

    def test_json_array_instead_of_an_object(self):
        self.refuse(lambda r: r.update({self.route(f"artifacts/{ARTIFACT_ID}"):
                                        {"text": "[1, 2]"}}), ("ci-read",))

    def test_reply_longer_than_the_bound_is_cut_off(self):
        self.refuse(lambda r: r.update({self.route(f"artifacts/{ARTIFACT_ID}"): {"flood": 5000}}),
                    ("download-size",), [(tool, "JSON_LIMIT", 1000)])

    def test_overrun_kills_the_process_quickly(self):
        with Env() as env:
            env.serve(Truth(), lambda r: r.update({f"repos/{REPO}/flood": {"flood": 3 * 1024 * 1024}}))
            with mock.patch.object(tool, "GH_COMMAND", [str(env.gh)]):
                with self.assertRaises(tool.Refusal) as caught:
                    tool.run_gh(f"repos/{REPO}/flood", 1000)
        self.assertEqual(caught.exception.check, "download-size")

    def test_timeout(self):
        self.refuse(lambda r: r.update({self.route(f"artifacts/{ARTIFACT_ID}"): {"hang": True}}),
                    ("ci-read",), [(tool, "CALL_TIMEOUT", 1)])

    def test_error_text_has_no_escape_sequences(self):
        truth = Truth()
        with Env() as env:
            code, out, err = env.run(truth, edit=lambda r: r.update(
                {self.route(f"artifacts/{ARTIFACT_ID}"):
                 {"exit": 4, "stderr": "\x1b[31mboom\x1b[0m\n"}}))
            self.assertNotIn("\x1b", err)
            self.assertIn("boom", err)


class MutationTests(unittest.TestCase):
    def mutate(self, names):
        return tuple((name, needs, (lambda *args: None) if name in names else function)
                     for name, needs, function in tool.CHECKS)

    def test_the_consistent_case_passes_under_the_real_checks(self):
        truth = Truth()
        record = tool.verify(truth.expected(), truth.facts(), truth.zip, tool.load_setup_tool())
        self.assertEqual(record["checks"], [name for name, _, _ in tool.CHECKS])

    def test_every_check_belongs_to_exactly_one_unit(self):
        seen = []
        for unit in units():
            seen.extend(unit_members(unit))
        self.assertEqual(sorted(seen), sorted(name for name, _, _ in tool.CHECKS))

    def test_every_unit_has_a_refusal_case(self):
        targets = {case.unit for case in CASES}
        self.assertEqual(set(units()) - targets, set())

    def test_disabling_any_unit_lets_one_of_its_cases_through(self):
        setup = tool.load_setup_tool()
        for unit in units():
            accepted = []
            for case in (case for case in CASES if case.unit == unit):
                truth, flags = case.build()
                try:
                    tool.verify(truth.expected(**flags), truth.facts(), truth.zip, setup,
                                checks=self.mutate(unit_members(unit)))
                except tool.Refusal:
                    continue
                accepted.append(case.label)
            with self.subTest(unit):
                self.assertTrue(accepted, f"no case notices the loss of {unit}")

    def test_the_real_checks_fail_closed_when_a_value_is_missing(self):
        truth = Truth()
        dropped = tuple(entry for entry in tool.CHECKS if entry[0] != "archive-members")
        with mock.patch.object(tool, "CHECKS", dropped):
            with self.assertRaises(tool.Refusal) as caught:
                tool.verify(truth.expected(), truth.facts(), truth.zip, tool.load_setup_tool())
        self.assertEqual(caught.exception.check, "internal")


PROVENANCE_KEYS = {
    "schema", "rehearsal", "published", "repo", "workflow_name", "workflow_path", "event",
    "run_id", "run_attempt", "head_sha", "head_branch", "artifact_id", "artifact_name",
    "container_sha256", "archive_name", "archive_sha256", "core_sha256", "tag_input",
    "tag_target", "verified_at", "checks",
}


class StagingTests(unittest.TestCase):
    def test_identical_rerun_writes_nothing(self):
        truth = Truth()
        with Env() as env:
            self.assertEqual(env.run(truth)[0], 0)
            before = snapshot(env.stage_root, directory_times=True)
            code, out, err = env.run(truth, now="2027-02-02T00:00:00Z")
            self.assertEqual((code, err), (0, ""))
            self.assertIn("already staged", out)
            self.assertEqual(snapshot(env.stage_root, directory_times=True), before)

    def test_different_content_at_the_final_path_is_refused(self):
        truth = Truth()
        damage = {
            "archive": lambda final: (final / truth.name).write_bytes(b"other"),
            "checksum": lambda final: (final / "SHA256SUMS").write_text("0  x\n"),
            "identity": lambda final: (final / "provenance.json").write_text(
                (final / "provenance.json").read_text().replace(HEAD, OTHER)),
            "extra file": lambda final: (final / "extra").write_text("x"),
        }
        for label, change in damage.items():
            with self.subTest(label), Env() as env:
                self.assertEqual(env.run(truth)[0], 0)
                change(env.stage_root / truth.stem)
                before = snapshot(env.stage_root)
                code, out, err = env.run(truth)
                self.assertEqual((code, refused_check(err)), (1, "stage-exists"))
                self.assertEqual(snapshot(env.stage_root), before)

    def test_stage_root_must_lie_inside_local_without_links(self):
        truth = Truth()
        with Env() as env:
            outside = env.scratch / "elsewhere"
            outside.mkdir()
            (env.checkout / ".local" / "link").symlink_to(outside)
            (env.checkout / ".local" / "plain").write_text("file")
            roots = {
                "outside the checkout": str(outside),
                "checkout root": str(env.checkout),
                "the local directory itself": str(env.checkout / ".local"),
                "dot dot escape": str(env.checkout / ".local" / ".." / "tracked"),
                "through a symlink": str(env.checkout / ".local" / "link" / "stage"),
                "a symlink": str(env.checkout / ".local" / "link"),
                "a regular file": str(env.checkout / ".local" / "plain"),
                "below a regular file": str(env.checkout / ".local" / "plain" / "stage"),
            }
            for label, root in roots.items():
                with self.subTest(label):
                    start = len(CALLS)
                    (env.fixtures / "calls.log").unlink(missing_ok=True)
                    code, out, err = env.run(truth, **{"stage-root": root})
                    self.assertEqual((code, refused_check(err)), (1, "stage-root"), err)
                    self.assertEqual(len(CALLS), start)
            self.assertEqual(list(outside.iterdir()), [])
            self.assertFalse((env.checkout / "tracked").exists())

    def test_missing_stage_root_is_created_private(self):
        truth = Truth()
        with Env() as env:
            root = env.checkout / ".local" / "one" / "two"
            code, out, err = env.run(truth, **{"stage-root": str(root)})
            self.assertEqual((code, err), (0, ""))
            for path in (root.parent, root, root / truth.stem):
                self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o700, path)

    def test_modes_and_provenance_shape(self):
        truth = Truth()
        with Env() as env:
            self.assertEqual(env.run(truth)[0], 0)
            final = env.stage_root / truth.stem
            self.assertEqual(stat.S_IMODE(final.stat().st_mode), 0o700)
            for path in final.iterdir():
                self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600, path)
            text = (final / "provenance.json").read_text()
            record = json.loads(text)
            self.assertEqual(set(record), PROVENANCE_KEYS)
            self.assertEqual(record["verified_at"], "2026-01-01T00:00:00Z")
            self.assertEqual(record["checks"], [name for name, _, _ in tool.CHECKS])
            self.assertNotIn(str(env.scratch), text)
            self.assertFalse([value for value in record.values()
                              if isinstance(value, str) and value.startswith("/")])

    def test_staging_survives_a_checksum_verification(self):
        truth = Truth()
        with Env() as env:
            env.run(truth)
            final = env.stage_root / truth.stem
            line = (final / "SHA256SUMS").read_text().rstrip("\n")
            digest, name = line.split("  ")
            self.assertEqual(digest, hashlib.sha256((final / name).read_bytes()).hexdigest())


def only_for(fragment, real, error):
    """Wrap an os function so it fails for paths holding fragment and passes through otherwise."""
    def call(path, *args, **kwargs):
        if fragment in os.fspath(path):
            raise error
        return real(path, *args, **kwargs)
    return call


class UndoAndCommitTests(unittest.TestCase):
    def test_a_failed_cleanup_is_reported_and_does_not_claim_nothing_was_staged(self):
        truth = Truth()
        real_write = tool._write_new
        calls = []

        def second_write_fails(path, data):
            calls.append(path)
            if len(calls) == 2:
                raise OSError(28, "injected disk full")
            return real_write(path, data)

        with Env() as env:
            with mock.patch.object(tool, "_write_new", second_write_fails), \
                    mock.patch.object(os, "unlink",
                                      only_for(".partial-", os.unlink, PermissionError(13, "denied"))):
                code, out, err = env.run(truth)
            leftovers = [path.name for path in env.stage_root.iterdir()]
        self.assertEqual(code, 1, err)
        self.assertNotIn("Nothing was staged", err)
        self.assertEqual(len(leftovers), 1)
        self.assertTrue(leftovers[0].startswith(".partial-"))
        self.assertIn(leftovers[0], err)
        self.assertIn("remove", err)

    def test_a_clean_undo_still_says_nothing_was_staged(self):
        truth = Truth()
        with Env() as env:
            with mock.patch.object(tool, "_write_new", side_effect=OSError(28, "injected")):
                code, out, err = env.run(truth)
            self.assertEqual(list(env.stage_root.iterdir()), [])
        self.assertEqual(code, 1)
        self.assertIn("Nothing was staged", err)

    def test_a_failed_root_sync_after_the_rename_keeps_the_staging_and_warns(self):
        truth = Truth()
        real_sync = tool._sync_directory

        def root_sync_fails(path):
            if pathlib.Path(path).name == "stage":
                raise OSError(5, "injected sync failure")
            return real_sync(path)

        with Env() as env:
            with mock.patch.object(tool, "_sync_directory", root_sync_fails):
                code, out, err = env.run(truth)
            final = env.stage_root / truth.stem
            names = sorted(path.name for path in final.iterdir()) if final.is_dir() else None
        self.assertEqual(code, 0, err)
        self.assertEqual(names, sorted([truth.name, "SHA256SUMS", "provenance.json"]))
        self.assertIn("Warning", err)
        self.assertIn("Staged", out)

    def test_stale_partial_directories_are_swept_before_staging(self):
        truth = Truth()
        with Env() as env:
            stale = env.stage_root / ".partial-0123456789ab"
            stale.mkdir()
            (stale / "SHA256SUMS").write_text("left behind")
            outside = env.scratch / "outside"
            outside.mkdir()
            (outside / "keep").write_text("keep")
            (env.stage_root / ".partial-aaaaaaaaaaaa").symlink_to(outside)
            unrelated = env.stage_root / ".partial-not-a-partial"
            unrelated.mkdir()
            code, out, err = env.run(truth)
            names = sorted(path.name for path in env.stage_root.iterdir())
            kept = (outside / "keep").read_text()
        self.assertEqual(code, 0, err)
        self.assertNotIn(".partial-0123456789ab", err)
        self.assertIn(".partial-aaaaaaaaaaaa", err)
        self.assertNotIn(".partial-0123456789ab", names)
        self.assertIn(".partial-aaaaaaaaaaaa", names)
        self.assertIn(".partial-not-a-partial", names)
        self.assertEqual(kept, "keep")


class OsErrorRefusalTests(unittest.TestCase):
    def test_an_unreadable_existing_directory_is_a_stage_exists_refusal(self):
        truth = Truth()
        with Env() as env:
            self.assertEqual(env.run(truth)[0], 0)
            with mock.patch.object(os, "listdir", only_for(truth.stem, os.listdir,
                                                           PermissionError(13, "denied"))):
                code, out, err = env.run(truth)
        self.assertEqual((code, refused_check(err)), (1, "stage-exists"), err)

    def test_an_uninspectable_stage_root_is_a_stage_root_refusal(self):
        truth = Truth()
        with Env() as env:
            with mock.patch.object(os, "lstat", only_for(str(env.stage_root), os.lstat,
                                                         PermissionError(13, "denied"))):
                code, out, err = env.run(truth)
            self.assertEqual(list(env.stage_root.iterdir()), [])
        self.assertEqual((code, refused_check(err)), (1, "stage-root"), err)

    def test_the_final_rename_does_not_replace_a_directory_that_appeared_meanwhile(self):
        truth = Truth()
        real_sync = tool._sync_directory

        def other_run_wins(path):
            real_sync(path)
            if pathlib.Path(path).name.startswith(".partial-"):
                (pathlib.Path(path).parent / truth.stem).mkdir()

        with Env() as env:
            with mock.patch.object(tool, "_sync_directory", other_run_wins):
                code, out, err = env.run(truth)
            names = sorted(path.name for path in env.stage_root.iterdir())
            appeared = list((env.stage_root / truth.stem).iterdir())
        self.assertEqual((code, refused_check(err)), (1, "stage-exists"), err)
        self.assertEqual(names, [truth.stem])
        self.assertEqual(appeared, [])


def check_call_shape(call, repo):
    """A recorded gh call must be a plain read of one repository endpoint."""
    if not call or call[0] != "api" or len(call) < 2:
        return f"not an api call: {call}"
    endpoint, flags = call[-1], call[1:-1]
    if flags and flags != ["--allow-escape-sequences"]:
        return f"unexpected flags: {flags}"
    if not endpoint.startswith(f"repos/{repo}/") or re.search(r"[\s]", endpoint):
        return f"endpoint outside the repository: {endpoint}"
    return None


WRITE_WORDS = {"release", "secret", "pr", "issue", "gist", "label",
               "POST", "PUT", "PATCH", "DELETE", "--method", "-X", "--input", "--field",
               "--raw-field", "-f", "-F", "--hostname"}


class ReadOnlyTests(unittest.TestCase):
    def test_a_consistent_run_issues_only_plain_api_reads(self):
        start = len(CALLS)
        with Env() as env:
            self.assertEqual(env.run(Truth())[0], 0)
        self.assertTrue(CALLS[start:])
        for call in CALLS[start:]:
            self.assertIsNone(check_call_shape(call, REPO), call)

    def test_the_shape_check_rejects_writes(self):
        bad = [["release", "create", "v1"], ["api", "--method", "POST", f"repos/{REPO}/x"],
               ["api", "-f", "a=b", f"repos/{REPO}/x"], ["api", "repos/other/repo/x"],
               ["run", "rerun", "1"], ["api", "-X", "DELETE", f"repos/{REPO}/x"], []]
        for call in bad:
            with self.subTest(call):
                self.assertIsNotNone(check_call_shape(call, REPO))

    def test_the_tool_source_has_no_write_vocabulary(self):
        tree = ast.parse(TOOL_PATH.read_text(encoding="utf-8"))
        found = {node.value for node in ast.walk(tree)
                 if isinstance(node, ast.Constant) and isinstance(node.value, str)}
        self.assertEqual(found & WRITE_WORDS, set())

    def test_the_tool_is_not_part_of_the_archive(self):
        setup = tool.load_setup_tool()
        self.assertNotIn("tools/promote-rehearsal.py", setup.ARCHIVE_MEMBERS)
        self.assertEqual(len(setup.ARCHIVE_MEMBERS), 9)
        for relative in ("CMakeLists.txt", ".github/workflows/public-history.yml",
                         "tools/check-linux-candidate.sh"):
            self.assertNotIn("promote-rehearsal", (ROOT / relative).read_text(encoding="utf-8"),
                             relative)


MUTATING = ("open", "fsync", "rename", "mkdir", "unlink", "rmdir", "chmod", "fdopen")
WRITE_FLAGS = os.O_WRONLY | os.O_RDWR | os.O_CREAT | os.O_TRUNC | os.O_APPEND


@contextlib.contextmanager
def instrumented(hook):
    """Call hook(name) before each mutating os call of the tool."""
    originals = {name: getattr(os, name) for name in MUTATING}

    def wrap(name):
        def call(*args, **kwargs):
            flags = args[1] if len(args) > 1 else kwargs.get("flags", 0)
            if name != "open" or flags & WRITE_FLAGS:
                hook(name)
            return originals[name](*args, **kwargs)
        return call

    for name in MUTATING:
        setattr(os, name, wrap(name))
    try:
        yield
    finally:
        for name, original in originals.items():
            setattr(os, name, original)


class FaultSweepTests(unittest.TestCase):
    def prepared(self):
        truth = Truth()
        built = {}
        record = tool.verify(truth.expected(), truth.facts(), truth.zip, tool.load_setup_tool(),
                             built=built)
        record["repo"] = REPO
        record["verified_at"] = "2026-01-01T00:00:00Z"
        return truth, record, built["archive"]

    def sweep(self, make_root):
        truth, record, archive = self.prepared()
        events = []
        with tempfile.TemporaryDirectory() as scratch:
            base = pathlib.Path(os.path.realpath(scratch))
            root = make_root(base / "count")
            with instrumented(events.append):
                final, written = tool.stage(record, archive, root)
            self.assertTrue(written)
            self.assertEqual(sorted(path.name for path in final.iterdir()),
                             sorted([truth.name, "SHA256SUMS", "provenance.json"]))
        for failing in range(len(events)):
            with tempfile.TemporaryDirectory() as scratch:
                base = pathlib.Path(os.path.realpath(scratch))
                root = make_root(base / "run")
                before = snapshot(base)
                counter = []

                def hook(name, target=failing):
                    counter.append(name)
                    if len(counter) == target + 1:
                        raise OSError(5, f"injected failure in {name}")

                with instrumented(hook), self.subTest(call=failing, name=events[failing]):
                    if failing == len(events) - 1 and events[failing] == "fsync":
                        # The root sync after the rename: the staging stands, with a warning.
                        with contextlib.redirect_stderr(io.StringIO()) as warned:
                            final, written = tool.stage(record, archive, root)
                        self.assertTrue(written)
                        self.assertEqual(sorted(path.name for path in final.iterdir()),
                                         sorted([truth.name, "SHA256SUMS", "provenance.json"]))
                        self.assertIn("Warning", warned.getvalue())
                        continue
                    with self.assertRaises(tool.StageFailed):
                        tool.stage(record, archive, root)
                    self.assertEqual(snapshot(base), before)
        return events

    def test_failure_at_every_staging_step_leaves_nothing(self):
        def existing(path):
            path.mkdir()
            return path / "stage"
        def prepared_root(path):
            root = existing(path)
            root.mkdir()
            return root
        events = self.sweep(prepared_root)
        first_fsync = events.index("fsync")
        self.assertGreater(len(events) - 1, first_fsync + 1,
                           "the sweep never failed after the archive file was written")
        self.assertIn("rename", events)

    def test_failure_leaves_no_created_parent_directories(self):
        def missing(path):
            path.mkdir()
            return path / "one" / "two"
        events = self.sweep(missing)
        self.assertEqual(events[:2], ["mkdir", "mkdir"])


def describe_log(truth, *, archive=None, core=None, container=None, extra=()):
    stamp = "2026-01-01T00:00:00.1234567Z"
    archive = archive or sha256(truth.tarball)
    core = core or truth.core_sha
    lines = [f"{stamp} \x1b[36;1mEXPECTED_ARCHIVE_SHA256: \x1b[0m{archive}",
             f"{stamp} \x1b[36;1mEXPECTED_CORE_SHA256: \x1b[0m{core}",
             f"{stamp}   EXPECTED_RUN_ID: {RUN_ID}",
             f"{stamp} EXPECTED_ARCHIVE_SHA256: {archive}",
             f"{stamp} EXPECTED_CORE_SHA256: {core}"]
    lines.append(f"{stamp} SHA256 digest of downloaded artifact is {container or sha256(truth.zip)}")
    lines.extend(f"{stamp} {line}" for line in extra)
    return "\r\n".join(lines) + "\r\n"


class DescribeRunTests(unittest.TestCase):
    JOB_ID = 555

    def routes(self, truth, *, run=None, artifacts=None, log=None, jobs=None):
        base = f"repos/{REPO}/actions"
        record = {"id": int(RUN_ID), "status": "completed", "conclusion": "success",
                  "event": "push", "run_attempt": int(ATTEMPT), "head_sha": HEAD}
        record.update(run or {})
        listing = {"artifacts": [truth.artifact] if artifacts is None else artifacts}
        job_list = {"jobs": [{"name": "linux-candidate", "id": 1, "run_attempt": int(ATTEMPT)},
                             {"name": "verify-linux-candidate", "id": self.JOB_ID,
                              "run_attempt": int(ATTEMPT)}] if jobs is None else jobs}
        return {
            f"{base}/runs/{RUN_ID}": {"json": record},
            f"{base}/runs/{RUN_ID}/artifacts": {"json": listing},
            f"{base}/runs/{RUN_ID}/attempts/{ATTEMPT}/jobs?per_page=100": {"json": job_list},
            f"{base}/jobs/{self.JOB_ID}/logs": {"text": describe_log(truth) if log is None else log},
        }

    def describe(self, truth=None, **routes):
        truth = truth or Truth()
        with Env() as env:
            before = snapshot(env.stage_root)
            result = env.run(truth, ["--describe-run", RUN_ID, "--repo", REPO],
                             edit=lambda table: table.update(self.routes(truth, **routes)))
            self.assertEqual(snapshot(env.stage_root), before)
            return result

    def test_values_are_printed_as_copyable_flags(self):
        truth = Truth()
        code, out, err = self.describe(truth)
        self.assertEqual((code, err), (0, ""))
        lines = [line for line in out.splitlines() if line.startswith("--")]
        self.assertEqual(lines, [
            f"--artifact-id {ARTIFACT_ID}", f"--run-id {RUN_ID}", f"--run-attempt {ATTEMPT}",
            f"--tag-target {HEAD}", f"--archive-sha256 {sha256(truth.tarball)}",
            f"--core-sha256 {truth.core_sha}", f"--container-sha256 {sha256(truth.zip)}"])
        self.assertIn("verify nothing by themselves", out)

    def test_the_log_call_is_the_only_one_with_a_flag(self):
        start = len(CALLS)
        self.describe()
        flagged = [call for call in CALLS[start:] if len(call) > 2]
        self.assertEqual(len(flagged), 1)
        self.assertEqual(flagged[0][1], "--allow-escape-sequences")
        self.assertTrue(flagged[0][-1].endswith("/logs"))

    def test_unsafe_or_ambiguous_runs_print_no_flag_lines(self):
        truth = Truth()
        other = flip_hex(sha256(truth.tarball))
        second = Truth(artifact_edit=set_key("id", 9102)).artifact
        expired = dict(truth.artifact, expired=True)
        cases = {
            "two values for one name": dict(log=describe_log(
                truth, extra=[f"EXPECTED_ARCHIVE_SHA256: {other}"])),
            "name missing": dict(log=describe_log(truth).replace("EXPECTED_CORE_SHA256", "OTHER")),
            "uppercase value": dict(log=describe_log(truth, core=truth.core_sha.upper())),
            "container line differs": dict(log=describe_log(truth, container=other)),
            "run not successful": dict(run={"conclusion": "failure"}),
            "run not a push": dict(run={"event": "workflow_dispatch"}),
            "run not completed": dict(run={"status": "in_progress"}),
            "run id differs": dict(run={"id": 1}),
            "no artifact": dict(artifacts=[]),
            "only an expired artifact": dict(artifacts=[expired]),
            "two artifacts": dict(artifacts=[truth.artifact, second]),
            "no verifier job": dict(jobs=[]),
        }
        for label, routes in cases.items():
            with self.subTest(label):
                code, out, err = self.describe(truth, **routes)
                self.assertEqual(code, 1, err)
                self.assertEqual(refused_check(err), "describe-run")
                self.assertFalse([line for line in out.splitlines() if line.startswith("--")])

    def test_escape_sequences_never_reach_the_output(self):
        code, out, err = self.describe()
        self.assertNotIn("\x1b", out + err)

    def test_describe_run_cannot_be_combined_with_rehearsal_flags(self):
        with Env() as env:
            for extra in (["--artifact-id", ARTIFACT_ID], ["--stage-root", str(env.stage_root)],
                          ["--archive-sha256", "a" * 64]):
                with self.subTest(extra):
                    code, out, err = env.run(Truth(), ["--describe-run", RUN_ID] + extra)
                    self.assertEqual(code, 2)
        self.assertFalse((pathlib.Path(env.fixtures) / "calls.log").exists())


def tearDownModule():
    for call in CALLS:
        problem = check_call_shape(call, REPO)
        if problem:
            raise AssertionError(problem)


if __name__ == "__main__":
    unittest.main()
