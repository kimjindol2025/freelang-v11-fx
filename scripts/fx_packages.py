"""Install pinned FX source packages and resolve their locked entry modules."""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

PROJECT = ".projectrc.json"
LOCK = "fx.lock.json"
NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_-]*")
DIGEST = re.compile(r"[a-f0-9]{64}")
COMMIT = re.compile(r"[a-f0-9]{40}")


class PackageError(Exception):
    pass


def read_json(path):
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise PackageError(f"{path} must contain a JSON object")
    return data


def entry_path(value):
    if not isinstance(value, str):
        raise PackageError("package entry must be a relative FX file path")
    entry = Path(value)
    if not entry.parts or entry.is_absolute() or ".." in entry.parts or entry.suffix not in {".fl", ".fx"}:
        raise PackageError(f"invalid package entry {value!r}")
    return entry


def copy_source(source, dest):
    dest.mkdir()
    for item in sorted(source.iterdir()):
        if item.name in {".git", ".fx", LOCK}:
            continue
        if item.is_symlink():
            raise PackageError(f"package cannot contain a symbolic link: {item}")
        target = dest / item.name
        if item.is_dir():
            copy_source(item, target)
        elif item.is_file():
            shutil.copyfile(item, target)
        else:
            raise PackageError(f"package must contain regular files and directories: {item}")


def tree_hash(root):
    digest = hashlib.sha256()
    for path in sorted(root.rglob("*")):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise PackageError(f"unsafe file in package: {path}")
        name = path.relative_to(root).as_posix().encode()
        digest.update(b"D" if path.is_dir() else b"F")
        digest.update(len(name).to_bytes(8, "big"))
        digest.update(name)
        if path.is_file():
            digest.update(path.stat().st_size.to_bytes(8, "big"))
            with path.open("rb") as data:
                for chunk in iter(lambda: data.read(1024 * 1024), b""):
                    digest.update(chunk)
    return digest.hexdigest()


def git_source(root, spec, destination, work):
    remote = spec["git"]
    revision = spec.get("rev")
    if not isinstance(remote, str) or not remote or not isinstance(revision, str) or not COMMIT.fullmatch(revision):
        raise PackageError("Git dependencies require a URL or path and a full lowercase commit SHA in rev")
    if not remote.startswith("https://"):
        location = root / remote
        if not location.is_dir():
            raise PackageError(f"Git dependency must use an HTTPS URL or local repository: {remote}")
        remote = str(location.resolve())

    env = {key: val for key, val in os.environ.items() if not key.startswith("GIT_")}
    env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
               GIT_ALLOW_PROTOCOL="https:file", GIT_TERMINAL_PROMPT="0")

    def git(*args, stdout=subprocess.PIPE):
        result = subprocess.run(["git", "-c", f"core.hooksPath={os.devnull}", "-C", str(work), *args],
                                env=env, stdout=stdout, stderr=subprocess.PIPE, check=False)
        if result.returncode:
            raise PackageError(result.stderr.decode(errors="replace").strip() or "Git command failed")
        return result.stdout

    work.mkdir()
    git("init", "--quiet", "--template=")
    git("fetch", "--quiet", "--no-tags", "--depth=1", "--", remote, revision)
    actual = git("rev-parse", "--verify", "FETCH_HEAD^{commit}").decode().strip()
    if actual != revision:
        raise PackageError(f"Git resolved {actual}, expected {revision}")
    archive = work / "archive.tar"
    with archive.open("wb") as stream:
        git("archive", "--format=tar", actual, stdout=stream)
    destination.mkdir()
    with tarfile.open(archive, "r:") as stream:
        for item in stream:
            path = Path(item.name)
            if path.is_absolute() or ".." in path.parts or not (item.isfile() or item.isdir()):
                raise PackageError(f"unsafe file in Git package: {item.name}")
            target = destination / path
            if item.isdir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with stream.extractfile(item) as source, target.open("xb") as output:
                    shutil.copyfileobj(source, output)
    return actual


def install(root):
    root = root.resolve()
    dependencies = read_json(root / PROJECT).get("dependencies", {})
    if not isinstance(dependencies, dict):
        raise PackageError("project dependencies must be a JSON object")

    packages = root / ".fx" / "packages"
    if not packages.resolve().is_relative_to(root):
        raise PackageError("package cache must be inside the project")
    packages.mkdir(parents=True, exist_ok=True)
    previous = read_json(root / LOCK).get("dependencies", {}) if (root / LOCK).is_file() else {}
    if not isinstance(previous, dict):
        raise PackageError(f"invalid package lock {root / LOCK}")
    with tempfile.TemporaryDirectory(prefix=".install-", dir=packages) as temporary:
        workspace = Path(temporary)
        locked = {}
        pending = []
        for i, (name, spec) in enumerate(sorted(dependencies.items())):
            if not NAME.fullmatch(name) or not isinstance(spec, dict) or ("path" in spec) == ("git" in spec):
                raise PackageError(f"invalid dependency {name!r}; choose either path or git")
            entry = entry_path(spec.get("entry", "main.fl"))
            staged = workspace / f"source-{i}"
            cache_parent = packages / name
            if not cache_parent.resolve().is_relative_to(packages.resolve()):
                raise PackageError("package cache path escapes the project")
            if "path" in spec:
                if not isinstance(spec["path"], str):
                    raise PackageError(f"invalid local path for {name}")
                source = (root / spec["path"]).resolve()
                if packages.resolve().is_relative_to(source):
                    raise PackageError("local package cannot contain the project's package cache")
                copy_source(source, staged)
                origin = {"path": spec["path"]}
            else:
                if not isinstance(spec.get("rev"), str) or not COMMIT.fullmatch(spec["rev"]):
                    raise PackageError(f"{name} must pin a Git commit SHA in rev")
                old = previous.get(name, {})
                digest = old.get("sha256") if isinstance(old, dict) else None
                if (isinstance(digest, str) and DIGEST.fullmatch(digest)
                        and old.get("git") == spec["git"] and old.get("rev") == spec["rev"]
                        and old.get("entry") == entry.as_posix()):
                    cached = cache_parent / digest
                    if cached.is_dir():
                        if cached.is_symlink() or not (cached / entry).is_file() or tree_hash(cached) != digest:
                            raise PackageError(f"cached package content has changed: {cached}")
                        locked[name] = old
                        continue
                actual = git_source(root, spec, staged, workspace / f"git-{i}")
                origin = {"git": spec["git"], "rev": actual}

            if not (staged / entry).is_file():
                raise PackageError(f"package {name} is missing entry {entry}")
            digest = tree_hash(staged)
            installed = cache_parent / digest
            locked[name] = {**origin, "sha256": digest, "entry": entry.as_posix()}
            pending.append((staged, installed, digest))

        for staged, installed, digest in pending:
            if not installed.parent.resolve().is_relative_to(packages.resolve()):
                raise PackageError("package cache path escapes the project")
            installed.parent.mkdir(exist_ok=True)
            if not installed.exists():
                try:
                    staged.rename(installed)
                except OSError:
                    if not installed.is_dir():
                        raise
            if installed.is_symlink() or tree_hash(installed) != digest:
                raise PackageError(f"cached package content has changed: {installed}")
        new_lock = workspace / LOCK
        new_lock.write_text(json.dumps({"format": 1, "dependencies": locked}, indent=2) + "\n", encoding="utf-8")
        destination = root / LOCK
        if not destination.exists() or destination.read_bytes() != new_lock.read_bytes():
            new_lock.replace(destination)
    return len(locked)


def resolve_package(source, name):
    if not NAME.fullmatch(name):
        raise PackageError(f"invalid package import pkg:{name}")
    for root in source.parents:
        lock = root / LOCK
        if lock.is_file():
            document = read_json(lock)
            entries = document.get("dependencies")
            if document.get("format") != 1 or not isinstance(entries, dict):
                raise PackageError(f"invalid package lock {lock}")
            package = entries.get(name)
            digest = package.get("sha256") if isinstance(package, dict) else None
            if not isinstance(digest, str) or not DIGEST.fullmatch(digest):
                raise PackageError(f"package {name} is not locked; run fx install")
            store = root / ".fx" / "packages" / name / digest
            entry = (store / entry_path(package.get("entry"))).resolve()
            if not entry.is_relative_to(store) or not entry.is_file():
                raise PackageError(f"package {name} is missing from the cache; run fx install")
            return entry
        if (root / PROJECT).is_file() and not any(parent.name == ".fx" for parent in root.parents):
            break
    raise PackageError(f"no package lock for pkg:{name}; run fx install")
