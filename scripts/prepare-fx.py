#!/usr/bin/env python3
"""Resolve file-scoped FX declarations before passing plain FX to CGC."""

import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path


TOKEN = re.compile(r""";[^\n]*|"(?:\\[\s\S]|[^"\\])*"|'[^'\n]*'|#\(|[()\[\]{}]|[^\s,;()\[\]{}"]+|["]""")
NAME = r"[A-Za-z_][A-Za-z0-9_?!-]*"
QUALIFIED = re.compile(rf"({NAME})/({NAME})")
TEMPLATE = re.compile(rf"(#\{{|\$\{{)(\$?{NAME}(?:/{NAME})?)\}}")
CLOSE = {"(": ")", "#(": ")", "[": "]", "{": "}"}
RECORD_FORMS = {"defstruct", "defrecord"}
FIELD_TYPES = {"any", "int", "float", "number", "bool", "nil", "string",
               "vector", "map", "function", "record"}


class SourceError(Exception):
    pass


@dataclass
class Form:
    token: re.Match
    children: list
    end: int

    @property
    def text(self):
        return self.token[0]

    @property
    def start(self):
        return self.token.start()

    @property
    def head(self):
        return self.children[0].text if self.text == "(" and self.children else ""


class Source:
    def __init__(self, path):
        self.path = path
        self.text = path.read_text(encoding="utf-8")
        self.forms = []
        stack = []
        for token in TOKEN.finditer(self.text):
            text = token[0]
            if text.startswith(";"):
                continue
            form = Form(token, [], token.end())
            if text == '"':
                self.fail(form, "닫히지 않은 문자열")
            if text in CLOSE.values():
                if not stack or CLOSE[stack[-1].text] != text:
                    self.fail(form, f"짝이 맞지 않는 괄호 {text}")
                stack.pop().end = token.end()
                continue
            (stack[-1].children if stack else self.forms).append(form)
            if text in CLOSE:
                stack.append(form)
        if stack:
            self.fail(stack[-1], f"닫히지 않은 괄호 {stack[-1].text}")

    def fail(self, form, message):
        line = self.text.count("\n", 0, form.start) + 1
        raise SourceError(f"{self.path}:{line}: {message}")

    def compose(self, form, render):
        return self.replace(form.start, form.end, form.children, render)

    def replace(self, start, end, forms, render):
        cursor = start
        pieces = []
        for item in forms:
            pieces.extend((self.text[cursor:item.start], render(item)))
            cursor = item.end
        return "".join(pieces) + self.text[cursor:end]


def name_of(form):
    return form.text.removeprefix("$")


class Module:
    def __init__(self, source, isolated, index, source_index):
        self.source = source
        self.source_index = source_index
        self.namespace = None
        self.names = {}
        self.exports = {}
        self.aliases = {}
        self.records = {}
        self.unqualified = {}
        for form in source.forms:
            if form.head == "ns":
                args = form.children[1:]
                if self.namespace or len(args) != 1 or not re.fullmatch(NAME, args[0].text):
                    source.fail(form, "(ns 이름) 선언이 필요합니다")
                self.namespace = args[0].text
        self.isolated = isolated or self.namespace is not None
        declared = set()
        for form in source.forms:
            is_record = form.head in RECORD_FORMS
            if not is_record and form.head not in {"defn", "define"}:
                continue
            if len(form.children) < 2:
                continue
            name = name_of(form.children[1])
            if name.startswith(("__fx_module_", "__fx_record_")):
                source.fail(form, f"컴파일러 예약 이름 {name}")
            if name in declared and (self.isolated or is_record or name in self.records):
                source.fail(form, f"중복된 선언 {name}")
            declared.add(name)
            if self.isolated or is_record:
                if not re.fullmatch(NAME, name):
                    source.fail(form, f"잘못된 선언 이름 {name}")
            if self.isolated:
                # Encode each byte so that CGC's C-name mangling cannot merge
                # names such as a-b and a_b.
                self.names[name] = f"__fx_module_{index}_{name.encode().hex()}"
            if is_record:
                self.records[name] = self.read_fields(form)
        self.declared = declared
        for form in source.forms:
            if form.head == "export":
                if len(form.children) < 2:
                    source.fail(form, "(export 이름 ...) 선언이 필요합니다")
                for item in form.children[1:]:
                    name = name_of(item)
                    if name not in declared:
                        source.fail(item, f"선언되지 않은 내보내기 {name}")
                    self.exports[name] = self.names.get(name, name)

    def read_fields(self, form):
        if len(form.children) != 3 or form.children[2].text != "[":
            self.source.fail(form, f"({form.head} 이름 [필드 ...]) 형식이 필요합니다")
        fields = {}
        for field in form.children[2].children:
            name, kind = field.text, "any"
            if field.text == "[" and len(field.children) == 2:
                name, kind = (item.text for item in field.children)
            if not re.fullmatch(NAME, name) or name in fields:
                self.source.fail(field, f"잘못되었거나 중복된 필드 {name}")
            if kind not in FIELD_TYPES:
                self.source.fail(field, f"지원하지 않는 필드 타입 {kind}")
            fields[name] = kind
        return fields

    def record_definition(self, form):
        name = name_of(form.children[1])
        fields = self.records[name]
        constructor = self.names.get(name, name)
        field_names = " ".join(map(json.dumps, fields))
        field_types = " ".join(map(json.dumps, fields.values()))
        params = " ".join(f"$__fx_record_field_{i}" for i in range(len(fields)))
        identity = f"{self.source_index}:{name}"
        schema = f'["{name}" [{field_names}] [{field_types}] "{identity}"]'
        return f"(defn {constructor} [{params}] (fl_record_make {schema} [{params}]))"

    def check_constructor(self, form, local):
        head = form.head
        if not head:
            return
        name = head.removeprefix("$")
        if name in local:
            return
        qualified = QUALIFIED.fullmatch(name)
        module = self
        if qualified:
            alias, name = qualified.groups()
            module = self.aliases.get(alias)
        if module and name in module.records:
            count = len(module.records[name])
            if len(form.children) - 1 != count:
                self.source.fail(form, f"{head} 생성자에는 인자가 {count}개 필요합니다")

    def resolve(self, text, form, local):
        name = text.lstrip("$@")
        prefix = text[:len(text) - len(name)]
        qualified = QUALIFIED.fullmatch(name)
        if qualified:
            alias, symbol = qualified.groups()
            target = self.aliases.get(alias)
            if target is None or symbol not in target.exports:
                self.source.fail(form, f"가져온 공개 심볼이 없습니다: {name}")
            return prefix + target.exports[symbol]
        if name not in local and name in self.names:
            return prefix + self.names[name]
        if self.isolated and name not in local and re.fullmatch(NAME, name):
            self.unqualified.setdefault(name, form)
        return text

    def render(self, form, local=frozenset()):
        source = self.source
        if form.text.startswith('"'):
            return TEMPLATE.sub(
                lambda match: match[1] + self.resolve(match[2], form, local) + "}", form.text)
        if form.text not in CLOSE:
            return self.resolve(form.text, form, local)
        items = form.children
        if form.head in {"ns", "require", "import", "export", "load"} | RECORD_FORMS:
            source.fail(form, f"{form.head} 선언은 최상위에서만 사용할 수 있습니다")
        self.check_constructor(form, local)
        if form.head in {"defn", "fn", "lambda"} and len(items) > 1:
            param_index = 2 if form.head == "defn" else 1
            if len(items) > param_index and items[param_index].text == "[":
                params = items[param_index]
                scoped = local | {name_of(p) for p in params.children}
                return source.compose(form, lambda item: (
                    source.text[item.start:item.end] if item is params or item is items[0]
                    else self.render(item, local if item is items[1] and param_index == 2 else scoped)
                ))
        if form.head in {"let", "loop", "for", "doseq"} and len(items) > 1 and items[1].text == "[":
            bindings = items[1]
            scoped = set(local)

            def render_pair(item):
                if not item.children:
                    return self.render(item, scoped)
                first = item.children[0]
                result = source.compose(item, lambda part:
                                        part.text if part is first else self.render(part, scoped))
                scoped.add(name_of(first))
                return result

            def render_bindings():
                if bindings.children and bindings.children[0].text == "[":
                    if form.head == "loop" and len(bindings.children) == 3:
                        first = bindings.children[0]
                        return source.compose(bindings, lambda item:
                                              render_pair(item) if item is first else self.render(item, scoped))
                    return source.compose(bindings, render_pair)
                cursor = 0
                pending = None

                def render_flat(item):
                    nonlocal cursor, pending
                    cursor += 1
                    if cursor % 2:
                        pending = name_of(item)
                        return item.text
                    value = self.render(item, scoped)
                    scoped.add(pending)
                    return value

                return source.compose(bindings, render_flat)

            return source.compose(form, lambda item: (
                item.text if item is items[0] else
                render_bindings() if item is bindings else self.render(item, scoped)
            ))
        if form.head in {"catch", "dotimes"} and len(items) > 2:
            binding = items[1]
            scoped = local | {name_of(binding)}
            return source.compose(form, lambda item: (
                item.text if item is items[0] or item is binding
                else self.render(item, local if form.head == "dotimes" and item is items[2] else scoped)
            ))
        if form.head == "define":
            return source.compose(form, lambda item: item.text if item is items[0] else self.render(item, local))
        return source.compose(form, lambda item: self.render(item, local))


class Frontend:
    def __init__(self):
        self.active = set()
        self.modules = {}
        self.source_indices = {}
        self.loaded = set()
        self.unscoped_names = set()

    def verify_isolation(self):
        for module in self.modules.values():
            for name, form in module.unqualified.items():
                if name in self.unscoped_names or name.startswith("__fx_module_"):
                    module.source.fail(form, f"모듈 외부 심볼 {name}은 별칭을 통해 가져와야 합니다")

    def expand(self, path, isolated=False):
        path = path.resolve()
        if path in self.active:
            if isolated:
                raise SourceError(f"{path}: 순환 모듈 의존성")
            return None, ""
        if isolated and path in self.modules:
            return self.modules[path], ""
        if not isolated and path in self.loaded:
            return None, ""
        source = Source(path)
        # Use canonical paths only to recognize repeated visits. The emitted
        # identity is the deterministic source ordinal in this compilation.
        source_index = self.source_indices.setdefault(path, len(self.source_indices))
        module = Module(source, isolated, len(self.modules), source_index)
        if module.isolated:
            self.modules[path] = module
        else:
            self.loaded.add(path)
            self.unscoped_names.update(module.declared)
        self.active.add(path)
        dependencies = []
        for form in source.forms:
            if form.head not in {"require", "import"}:
                continue
            items = form.children
            if len(items) not in {2, 4} or (len(items) == 4 and items[2].text != ":as"):
                source.fail(form, '(require "경로" :as 별칭) 형식이 필요합니다')
            target_path = self.path_argument(source, items[1])
            target, output = self.expand(target_path, isolated=True)
            alias = items[3].text if len(items) == 4 else (target.namespace or target_path.stem)
            if alias in module.aliases or not re.fullmatch(NAME, alias):
                source.fail(form, f"잘못되었거나 중복된 별칭 {alias}")
            module.aliases[alias] = target
            dependencies.append(output)

        def render(form):
            if form.head in {"ns", "export", "require", "import"}:
                return "\n" * source.text.count("\n", form.start, form.end)
            if form.head in RECORD_FORMS:
                if len(form.children) < 2:
                    source.fail(form, f"{form.head}에 이름이 필요합니다")
                return module.record_definition(form)
            if form.head == "load":
                if module.isolated:
                    source.fail(form, "격리된 모듈에서는 load 대신 require를 사용하세요")
                if len(form.children) != 2:
                    source.fail(form, '(load "경로") 형식이 필요합니다')
                _, output = self.expand(self.path_argument(source, form.children[1], legacy=True))
                return "\n" + output + "\n"
            if not module.isolated and not module.aliases and not module.records:
                return source.text[form.start:form.end]
            return module.render(form)

        output = source.replace(0, len(source.text), source.forms, render)
        self.active.remove(path)
        return module, "\n".join([*filter(None, dependencies), output])

    @staticmethod
    def path_argument(source, form, legacy=False):
        text = form.text
        if text.startswith('"') and text.endswith('"'):
            value = re.sub(r'\\(["\\])', r'\1', text[1:-1])
        elif legacy and text.startswith("'") and text.endswith("'"):
            value = text[1:-1]
        else:
            source.fail(form, "모듈 경로는 문자열이어야 합니다")
        return source.path.parent / value


if __name__ == "__main__":
    try:
        frontend = Frontend()
        _, output = frontend.expand(Path(sys.argv[1]))
        frontend.verify_isolation()
        Path(sys.argv[2]).write_text(output, encoding="utf-8")
    except (OSError, UnicodeError, SourceError, RecursionError) as exc:
        sys.exit(f"[FX-ERR] {exc}")
