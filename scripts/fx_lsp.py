"""FX language server using the source frontend and LSP stdio framing."""

import importlib
import json
from pathlib import Path
import re
from urllib.parse import unquote, urlsplit

frontend = importlib.import_module("prepare-fx")
validator = importlib.import_module("validate-fx")
DIRECTIVES = {"ns", "import", "require", "load", "export", "defstruct", "defrecord", "deftest"}
SYMBOL = re.compile(r"[$@]?[A-Za-z_][A-Za-z0-9_?!/-]*")
PREFIX = re.compile(r"[$@]?[A-Za-z_][A-Za-z0-9_?!/-]*$")


def position(text, offset):
    start = text.rfind("\n", 0, offset) + 1
    return {"line": text.count("\n", 0, offset),
            "character": len(text[start:offset].encode("utf-16-le")) // 2}


def offset(text, where):
    start = 0
    for _ in range(where["line"]):
        start = text.find("\n", start)
        if start < 0:
            return len(text)
        start += 1
    stop = text.find("\n", start)
    if stop < 0:
        stop = len(text)
    length = 0
    for i in range(start, stop):
        if length >= where["character"]:
            return i
        length += 2 if ord(text[i]) > 0xffff else 1
    return stop


def document_path(uri):
    url = urlsplit(uri)
    if url.scheme != "file" or url.netloc not in {"", "localhost"}:
        return None
    return Path(unquote(url.path)).resolve()


def source_range(text, start, end):
    return {"start": position(text, start), "end": position(text, end)}


def declaration_map(module):
    entries = {}
    for form in module.source.forms:
        if form.head in {"defn", "define", "defstruct", "defrecord"} and len(form.children) >= 2:
            name = form.children[1]
            entries[frontend.name_of(name)] = name
    return entries


def symbol_at(forms, at):
    for form in forms:
        if not form.start <= at <= form.end:
            continue
        if form.text in frontend.CLOSE:
            return symbol_at(form.children, at)
        if SYMBOL.fullmatch(form.text):
            return form.text.lstrip("$@")
    return None


def read_message(stream):
    size = None
    while True:
        line = stream.readline()
        if not line:
            return None
        if line in {b"\r\n", b"\n"}:
            break
        name, sep, value = line.partition(b":")
        if sep and name.lower() == b"content-length":
            size = int(value)
    if size is None or size < 0:
        raise ValueError("missing or invalid Content-Length")
    payload = stream.read(size)
    if len(payload) != size:
        return None
    return json.loads(payload.decode("utf-8"))


class Server:
    def __init__(self, stream):
        self.stream = stream
        self.documents = {}
        self.builtins = validator.builtin_names() | DIRECTIVES
        self.shutdown = False

    def send(self, message):
        payload = json.dumps({"jsonrpc": "2.0", **message}, ensure_ascii=False).encode("utf-8")
        self.stream.write(f"Content-Length: {len(payload)}\r\n\r\n".encode("ascii") + payload)
        self.stream.flush()

    def model(self, path, indexing=False):
        compiler = frontend.Frontend({path: doc["text"] for path, doc in self.documents.items()},
                                     index_file=path if indexing else None)
        module, _ = compiler.expand(path)
        compiler.verify_isolation()
        return module, compiler

    @staticmethod
    def index(module):
        entries = {key: (module.source, form) for key, form in declaration_map(module).items()}
        for alias, target in module.aliases.items():
            for key, form in declaration_map(target).items():
                if key in target.exports:
                    entries[f"{alias}/{key}"] = (target.source, form)
        return entries

    def diagnose(self, path, doc):
        text = doc["text"]
        diagnostics = []

        def add(start, message):
            end = min(start + 1, len(text))
            diagnostics.append({"range": source_range(text, start, end), "severity": 1,
                                "source": "FX", "message": message})

        try:
            module, compiler = self.model(path)
            extra_names = set(self.index(module)) | self.builtins
            for file in compiler.loaded - {path}:
                overlay = self.documents.get(file)
                source = frontend.Source(file, overlay["text"] if overlay else None)
                extra_names.update(frontend.Module(source, False, 0, 0).declared)

            def emit(_, line, col, message):
                lines = module.source.text.splitlines(keepends=True)
                start = sum(map(len, lines[:line - 1])) + col - 1
                add(min(start, len(text)), message)

            validator.validate(str(path), module.source.text, emit, extra_names)
        except frontend.SourceError as exc:
            add(exc.start if exc.path == path and exc.start is not None else 0, str(exc))
        except (OSError, UnicodeError, RecursionError) as exc:
            add(0, str(exc))
        self.send({"method": "textDocument/publishDiagnostics",
                   "params": {"uri": doc["uri"], "version": doc["version"], "diagnostics": diagnostics}})

    def refresh(self):
        for path, doc in self.documents.items():
            self.diagnose(path, doc)

    def lookup(self, method, params):
        path = document_path(params["textDocument"]["uri"])
        doc = self.documents.get(path)
        if not doc:
            return [] if method == "textDocument/completion" else None
        text = doc["text"]
        at = offset(text, params["position"])
        try:
            module, _ = self.model(path, indexing=True)
            entries = self.index(module)
        except (frontend.SourceError, OSError, UnicodeError, RecursionError):
            # Incomplete edits can still complete names declared elsewhere in
            # the open file when its delimiters have recovered.
            try:
                source = frontend.Source(path, text, recover=True)
                module = frontend.Module(source, False, 0, 0)
                entries = self.index(module)
            except (frontend.SourceError, OSError, UnicodeError, RecursionError):
                module = None
                entries = {}

        if method == "textDocument/completion":
            prefix = PREFIX.search(text[:at])
            prefix = prefix[0].lstrip("$@") if prefix else ""
            return [{"label": name, "kind": 3 if name in entries else 14}
                    for name in sorted(set(entries) | self.builtins) if name.startswith(prefix)]

        target = entries.get(symbol_at(module.source.forms, at)) if module else None
        if target:
            source, form = target
            return {"uri": source.path.as_uri(),
                    "range": source_range(source.original_text, form.start, form.end)}
        return None

    def dispatch(self, method, params):
        if method == "initialize":
            return {"capabilities": {"textDocumentSync": {"openClose": True, "change": 1},
                                     "completionProvider": {"triggerCharacters": ["/"]},
                                     "definitionProvider": True}}
        if method == "shutdown":
            self.shutdown = True
            return None
        if method in {"textDocument/completion", "textDocument/definition"}:
            return self.lookup(method, params)
        if method in {"textDocument/didOpen", "textDocument/didChange", "textDocument/didClose"}:
            doc = params["textDocument"]
            uri = doc["uri"]
            path = document_path(uri)
            if path is None:
                return None
            if method == "textDocument/didClose":
                self.documents.pop(path, None)
                self.send({"method": "textDocument/publishDiagnostics",
                           "params": {"uri": uri, "diagnostics": []}})
            else:
                text = doc["text"] if method.endswith("didOpen") else params["contentChanges"][-1]["text"]
                self.documents[path] = {"uri": uri, "version": doc.get("version"), "text": text}
            self.refresh()
        return None


def serve(incoming, outgoing):
    server = Server(outgoing)
    methods = {"initialize", "shutdown", "textDocument/completion", "textDocument/definition"}
    while True:
        try:
            request = read_message(incoming)
        except (ValueError, UnicodeError) as exc:
            server.send({"id": None, "error": {"code": -32700, "message": str(exc)}})
            continue
        if request is None:
            return 0
        if not isinstance(request, dict) or request.get("jsonrpc") != "2.0" or not isinstance(request.get("method"), str):
            server.send({"id": None, "error": {"code": -32600, "message": "Invalid Request"}})
            continue
        method = request["method"]
        if method == "exit":
            return 0 if server.shutdown else 1
        try:
            result = server.dispatch(method, request.get("params", {}))
            if "id" in request:
                if method in methods:
                    server.send({"id": request["id"], "result": result})
                else:
                    server.send({"id": request["id"], "error": {"code": -32601, "message": "Method not found"}})
        except (KeyError, IndexError, TypeError, ValueError) as exc:
            if "id" in request:
                server.send({"id": request["id"], "error": {"code": -32602, "message": str(exc)}})
