#!/usr/bin/env python3
"""Implement the CLI tools on the same FX source model used for builds."""

import argparse
import importlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from fx_packages import PackageError, install

frontend = importlib.import_module("prepare-fx")
Source, SourceError, Frontend = frontend.Source, frontend.SourceError, frontend.Frontend
validator = importlib.import_module("validate-fx")
ROOT = Path(__file__).resolve().parents[1]


def docs(path):
    parser = Frontend()
    module, _ = parser.expand(path)
    parser.verify_isolation()
    source = module.source
    sections = [f"# {module.namespace or path.stem}"]
    for form in source.forms:
        if form.head != "defn" or len(form.children) < 4 or form.children[2].text != "[":
            continue
        _, name, params, *body = form.children
        name_text = frontend.name_of(name)
        if (module.isolated or module.exports) and name_text not in module.exports:
            continue
        end = params.end
        if body[0].start == end and body[0].text.startswith(":"):
            end = body[0].end
        signature = f"(defn {name_text} {source.text[params.start:end]})"
        sections.append(f"## `{name_text}`\n\n```clojure\n{signature}\n```")
        if form.doc:
            try:
                sections.append(json.loads(form.doc))
            except json.JSONDecodeError:
                # FX keeps unrecognized escapes verbatim.
                sections.append(form.doc[1:-1])
    return "\n\n".join(sections) + "\n"


def run_tests(path):
    with tempfile.TemporaryDirectory(prefix="fx-test-") as directory:
        binary = Path(directory) / "suite"
        env = {**os.environ, "FX_TEST_MODE": "1"}
        build = subprocess.run(["bash", str(ROOT / "fl-build.sh"), str(path), str(binary)], env=env)
        if build.returncode:
            return build.returncode
        ran = subprocess.run([str(binary)])
        return ran.returncode if ran.returncode >= 0 else 128 - ran.returncode


def main():
    parser = argparse.ArgumentParser(prog="fx")
    commands = parser.add_subparsers(required=True, dest="command")
    commands.add_parser("install")
    doc_command = commands.add_parser("doc")
    doc_command.add_argument("file", type=Path)
    doc_command.add_argument("-o", "--output", type=Path)
    test_command = commands.add_parser("test")
    test_command.add_argument("file", type=Path)
    commands.add_parser("lsp")
    args = parser.parse_args()
    if args.command == "install":
        print(f"Locked {install(Path.cwd())} FX package(s)")
    elif args.command == "doc":
        output = docs(args.file)
        if args.output:
            if args.output.resolve() == args.file.resolve():
                raise ValueError("documentation output cannot overwrite the source file")
            args.output.write_text(output, encoding="utf-8")
        else:
            sys.stdout.write(output)
    elif args.command == "test":
        return run_tests(args.file)
    else:
        from fx_lsp import serve
        return serve(sys.stdin.buffer, sys.stdout.buffer)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, SourceError, PackageError, RecursionError) as exc:
        sys.exit(f"[FX-ERR] {exc}")
