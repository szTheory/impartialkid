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
        if encrypted:
            info.flag_bits |= 1
        if directory:
            bundle.writestr(zipfile.ZipInfo(member_name + "/"), b"")
        else:
            bundle.writestr(info, data)
        for other, body in extra:
            bundle.writestr(zipfile.ZipInfo(other), body)
    return buffer.getvalue()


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


class Truth:
    """One consistent set of generated CI facts, with every expectation derived by hashlib."""

    def __init__(self, *, candidate=None, zip_edit=None, artifact_edit=None, attempt_edit=None,
                 tag_input=None):
        self.tarball, self.name = make_tarball(**(candidate or {}))
        self.stem = self.name.removesuffix(".tar.gz")
        self.zip = make_zip(self.name, self.tarball)
        if zip_edit:
            self.zip = zip_edit(self)
        self.artifact = artifact_record(ARTIFACT_ID, self.stem, self.zip, HEAD, RUN_ID)
        self.attempt = attempt_record(RUN_ID, ATTEMPT, HEAD)
        if artifact_edit:
            artifact_edit(self.artifact)
        if attempt_edit:
            attempt_edit(self.attempt)
        self.tag_input = tag_input or HEAD
        self.core_sha = sha256(CORE)

    def flag_values(self):
        return {
            "artifact-id": ARTIFACT_ID, "run-id": RUN_ID, "run-attempt": ATTEMPT,
            "tag-target": self.tag_input,
            "archive-sha256": sha256(self.tarball), "core-sha256": self.core_sha,
            "container-sha256": sha256(self.zip), "repo": REPO,
        }

    def expected(self):
        values = self.flag_values()
        return tool.Expected(int(values["artifact-id"]), int(values["run-id"]),
                             int(values["run-attempt"]), values["tag-target"],
                             values["archive-sha256"], values["core-sha256"],
                             values["container-sha256"], values["tag-target"])

    def facts(self):
        return {"artifact": json.loads(json.dumps(self.artifact)),
                "attempt": json.loads(json.dumps(self.attempt))}

    def routes(self):
        base = f"repos/{REPO}/actions"
        return {
            f"{base}/artifacts/{ARTIFACT_ID}": {"json": self.artifact},
            f"{base}/runs/{RUN_ID}/attempts/{ATTEMPT}": {"json": self.attempt},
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

    def run(self, truth, argv=None, *, edit=None, **overrides):
        self.serve(truth, edit)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(tool, "GH_COMMAND", [str(self.gh)]), \
                mock.patch.object(tool, "CHECKOUT_ROOT", self.checkout), \
                mock.patch.object(tool, "utc_now", return_value="2026-01-01T00:00:00Z"), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                code = tool.main(self.argv(truth, **overrides) if argv is None else argv)
            except SystemExit as exit_:
                code = exit_.code
        self.collect()
        return code, out.getvalue(), err.getvalue()


def snapshot(root):
    result = {}
    for directory, names, files in os.walk(root):
        for name in names + files:
            path = pathlib.Path(directory) / name
            info = path.lstat()
            body = sha256(path.read_bytes()) if stat.S_ISREG(info.st_mode) else ""
            result[path.relative_to(root).as_posix()] = (stat.S_IFMT(info.st_mode),
                                                         stat.S_IMODE(info.st_mode), body,
                                                         info.st_mtime_ns)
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

    def test_fake_gh_subprocess_through_path_lookup(self):
        truth = Truth()
        with Env() as env:
            env.serve(truth)
            environment = dict(os.environ, PATH=str(env.gh.parent) + os.pathsep + os.environ["PATH"])
            done = subprocess.run(
                [sys.executable, "-B", str(TOOL_PATH)] + env.argv(truth),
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
candidate = setup.Candidate(b"core", "0" * 64, b"template")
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


if __name__ == "__main__":
    unittest.main()
