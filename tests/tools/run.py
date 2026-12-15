#!/usr/bin/env python3
"""End-to-end checks for the FX toolchain. Set CGC_BIN to a current compiler."""

import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
FX = ROOT / "fx"


def command(cwd, *args, ok=True):
    ran = subprocess.run([str(FX), *args], cwd=cwd, text=True, capture_output=True)
    assert (ran.returncode == 0) == ok, ran.stdout + ran.stderr
    return ran.stdout + ran.stderr


def put(path, text):
    path.write_text(text, encoding="utf-8")


def git(cwd, *args):
    return subprocess.check_output(["git", "-C", cwd, *args], text=True).strip()


def package_checks(root):
    local = root / "local"
    remote = root / "repo"
    project = root / "project"
    for path in (local, remote, project):
        path.mkdir()
    put(local / "main.fl", '(ns local)\n(export twice)\n(defn twice [$x] (* $x 2))\n')
    put(remote / "entry.fl", '(ns pinned)\n(export twice)\n(defn twice [$x] (+ $x 10))\n')
    put(remote / "post-install.sh", 'touch SHOULD-NOT-EXIST\n')
    git(remote, "init", "-q", "--template=")
    git(remote, "add", ".")
    git(remote, "-c", "user.name=FX Test", "-c", "user.email=fx@example.invalid", "commit", "-qm", "fixture")
    revision = git(remote, "rev-parse", "HEAD")
    put(remote / "entry.fl", '(ns pinned)\n(export twice)\n(defn twice [$x] 900)\n')
    git(remote, "add", "entry.fl")
    git(remote, "-c", "user.name=FX Test", "-c", "user.email=fx@example.invalid", "commit", "-qm", "different head")
    spec = {"dependencies": {"direct": {"path": "../local"},
                             "pinned": {"git": "../repo", "rev": revision, "entry": "entry.fl"}}}
    manifest = project / ".projectrc.json"
    lock = project / "fx.lock.json"
    put(manifest, json.dumps(spec))
    put(project / "main.fl", '(import "pkg:direct" :as l)\n(require "pkg:pinned" :as g)\n'
                             '(println (+ (l/twice 3) (g/twice 3)))\n')
    assert "no package lock" in command(project, "check", "main.fl", ok=False)
    assert "Locked 2" in command(project, "install")
    original = lock.read_bytes()
    assert json.loads(original)["dependencies"]["pinned"]["rev"] == revision
    assert not list(root.rglob("SHOULD-NOT-EXIST"))
    remote.rename(root / "offline")
    assert "Locked 2" in command(project, "install")
    assert lock.read_bytes() == original
    assert "\n19\n" in command(project, "run", "main.fl")

    put(local / "main.fl", '(ns local)\n(export twice)\n(defn twice [$x] 100)\n')
    spec["dependencies"]["zz-broken"] = {"path": "../missing"}
    put(manifest, json.dumps(spec))
    command(project, "install", ok=False)
    assert lock.read_bytes() == original
    assert "문법 검사 통과" in command(project, "check", "main.fl")

    broken = root / "symlink-project"
    outside = root / "outside"
    broken.mkdir()
    outside.mkdir()
    (broken / ".fx").symlink_to(outside, target_is_directory=True)
    put(broken / ".projectrc.json", "{}")
    assert "cache must be inside" in command(broken, "install", ok=False)
    assert not (outside / "packages").exists()
    print("packages=PASS")


def doc_and_test_checks(root):
    put(root / "library.fl",
        '(ns api)\n(export public)\n'
        '(defn public "A public 설명." [value:Int]:Int (+ value 1))\n'
        '(defn private "Internal." [] 0)\n'
        '(deftest dependency-test false)\n')
    output = command(root, "doc", "library.fl")
    assert "(defn public [value:Int]:Int)" in output and "A public 설명." in output
    assert "private" not in output and "Internal" not in output
    command(root, "doc", "library.fl", "-o", "api.md")
    assert (root / "api.md").read_text(encoding="utf-8") == output
    assert "cannot overwrite" in command(root, "doc", "library.fl", "-o", "library.fl", ok=False)
    put(root / "invalid.fl", '(defn invalid [value:Int]:Int "wrong")')
    assert "타입 힌트" in command(root, "doc", "invalid.fl", ok=False)
    print("doc=PASS")

    put(root / "suite.fl",
        '(require "library.fl" :as api)\n(deftest increments (= (api/public 3) 4))\n(deftest second true)\n')
    output = command(root, "test", "suite.fl")
    assert "PASS increments" in output and "PASS second" in output
    assert "dependency-test" not in output
    put(root / "failure.fl",
        '(ns failed)\n(deftest falsy false)\n(deftest thrown (throw "fixture error"))\n'
        '(deftest afterward true)\n')
    output = command(root, "test", "failure.fl", ok=False)
    assert "FAIL falsy" in output and "FAIL thrown" in output and "fixture error" in output
    assert "PASS afterward" in output
    put(root / "empty.fl", '(println "empty")')
    assert "no deftest declarations" in command(root, "test", "empty.fl", ok=False)
    print("test=PASS")


def lsp_checks(root):
    uri = (root / "editor.fl").as_uri()
    imported = (root / "library.fl").as_uri()
    with subprocess.Popen([FX, "lsp"], cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        def send(method, params=None, request_id=None):
            msg = {"jsonrpc": "2.0", "method": method, "params": params or {}}
            if request_id is not None:
                msg["id"] = request_id
            data = json.dumps(msg, ensure_ascii=False).encode()
            proc.stdin.write(f"Content-Length: {len(data)}\r\n\r\n".encode() + data)
            proc.stdin.flush()

        def receive():
            header = proc.stdout.readline()
            assert header.startswith(b"Content-Length: "), header
            size = int(header.split(b":", 1)[1])
            assert proc.stdout.readline() == b"\r\n"
            return json.loads(proc.stdout.read(size))

        send("initialize", request_id=1)
        assert receive()["result"]["capabilities"]["definitionProvider"]
        doc = {"uri": uri}
        text = '(require "library.fl" :as api)\n(defn local [] true)\n(do "한😀" (api/public 3) (local))'
        send("textDocument/didOpen", {"textDocument": {**doc, "text": text, "version": 1}})
        assert receive()["params"]["diagnostics"] == []

        send("textDocument/definition", {"textDocument": doc, "position": {"line": 2, "character": 15}}, 2)
        definition = receive()["result"]
        assert definition["uri"] == imported and definition["range"]["start"] == {"line": 2, "character": 6}
        send("textDocument/definition", {"textDocument": doc, "position": {"line": 2, "character": 28}}, 3)
        assert receive()["result"]["uri"] == uri

        incomplete = '(require "library.fl" :as api)\n(api/pu'
        send("textDocument/didChange", {"textDocument": {**doc, "version": 2},
                                        "contentChanges": [{"text": incomplete}]})
        assert receive()["params"]["diagnostics"]
        send("textDocument/completion", {"textDocument": doc, "position": {"line": 1, "character": 7}}, 4)
        assert [option["label"] for option in receive()["result"]] == ["api/public"]

        send("textDocument/didChange", {"textDocument": {**doc, "version": 3},
                                        "contentChanges": [{"text": "(not-defined)"}]})
        assert "not-defined" in receive()["params"]["diagnostics"][0]["message"]
        send("textDocument/didClose", {"textDocument": doc})
        assert receive()["params"]["diagnostics"] == []
        send("shutdown", request_id=5)
        assert receive()["result"] is None
        send("exit")
        assert proc.wait(timeout=5) == 0
    print("lsp=PASS")


with tempfile.TemporaryDirectory(prefix="fx-tools-") as temporary:
    root = Path(temporary)
    package_checks(root)
    doc_and_test_checks(root)
    lsp_checks(root)
