"""Parse optional defn contracts and check source expressions conservatively."""

from dataclasses import dataclass
import re


# The guard codes are shared with runtime/error.c. Number includes both
# numeric tags; Any imposes no restriction.
TYPES = {
    "Any": "*", "String": "s", "Int": "i", "Integer": "i", "Float": "F",
    "Number": "n", "Bool": "B", "Boolean": "B", "Nil": "N",
    "Vector": "v", "Array": "v", "Map": "m", "Record": "r", "Function": "f",
}
LABELS = {
    "s": "String", "i": "Int", "F": "Float", "B": "Bool", "N": "Nil",
    "v": "Vector", "m": "Map", "r": "Record", "f": "Function", "n": "Number",
}
NUMBER = frozenset({"i", "F"})
NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_?!-]*")
INT = re.compile(r"-?[0-9]+")
FLOAT = re.compile(r"-?[0-9]+\.[0-9]*")
DELIMITERS = {"(", "#(", "[", "{"}
BUILTIN_RESULTS = {
    "str": "s", "str-join": "s", "join": "s", "str-repeat": "s",
    "str-trim": "s", "str-upper": "s", "str-lower": "s",
    "type-of": "s", "json-stringify": "s", "length": "i", "count": "i",
    "list": "v", "range": "v", "memory-stats": "m", "=": "B", "!=": "B",
    "<": "B", ">": "B", "<=": "B", ">=": "B", "not": "B", "nil?": "B",
}


def symbol(form):
    return form.text.removeprefix("$")


@dataclass(frozen=True)
class Parameter:
    name: str
    code: str
    native_name: str


@dataclass(frozen=True)
class Signature:
    name: str
    parameters: tuple[Parameter, ...]
    result: str
    body_index: int

    def metadata(self):
        parameters = "".join(param.code for param in self.parameters)
        return f'(__fx_type_hints "{self.name}" "{parameters}" "{self.result}")'


def read_signature(source, form):
    if form.head not in {"defn", "fn", "lambda"}:
        return None
    index = 2 if form.head == "defn" else 1
    items = form.children
    if len(items) <= index or items[index].text != "[":
        return None
    params = items[index]
    result = "*"
    body_index = index + 1
    annotated = any(":" in p.text for p in params.children)
    if len(items) > body_index:
        candidate = items[body_index]
        # A spaced keyword can already be the function's first body value.
        if candidate.start == params.end and candidate.text.startswith(":"):
            annotated = True
            result = TYPES.get(candidate.text[1:])
            if result is None:
                source.fail_type(candidate, f"알 수 없는 반환 타입 {candidate.text[1:]!r}")
            body_index += 1
    if not annotated:
        return None
    if form.head != "defn":
        source.fail_type(form, "타입 힌트는 defn 선언에서 사용할 수 있습니다")
    if len(items) <= body_index:
        source.fail_type(form, "타입 힌트가 있는 defn에는 본문이 필요합니다")
    name = symbol(items[1])
    if not NAME.fullmatch(name):
        source.fail_type(items[1], f"잘못된 함수 이름 {name!r}")
    names = set()
    parameters = []
    for i, item in enumerate(params.children):
        param, colon, hint = symbol(item).partition(":")
        if not NAME.fullmatch(param) or (param != "_" and param in names):
            source.fail_type(item, f"잘못되었거나 중복된 매개변수 {param!r}")
        code = TYPES.get(hint) if colon else "*"
        if code is None:
            source.fail_type(item, f"알 수 없는 매개변수 타입 {hint!r}")
        names.add(param)
        native_name = f"__fx_type_param_{form.start}_{i}" if param != "_" else "_"
        parameters.append(Parameter(param, code, native_name))
    return Signature(name, tuple(parameters), result, body_index)


@dataclass(frozen=True)
class Value:
    kinds: frozenset[str] | None = None
    signature: Signature | None = None
    parameter: str | None = None
    branches: tuple = ()


UNKNOWN = Value()
NEVER = Value(frozenset())


def known(code):
    if code == "*":
        return UNKNOWN
    return Value(NUMBER if code == "n" else frozenset({code}))


def join(branches):
    choices = [(form, value) for form, value in branches if value != NEVER]
    if not choices:
        return NEVER
    if any(value.kinds is None for _, value in choices):
        return Value(branches=tuple(choices))
    return Value(frozenset().union(*(value.kinds for _, value in choices)),
                 branches=tuple(choices))


class TypeChecker:
    def __init__(self, module):
        self.module = module
        self.source = module.source
        self.mutable = set()
        self.find_assignments(self.source.forms)

    def find_assignments(self, forms):
        for form in forms:
            if form.head == "set!" and len(form.children) > 1:
                self.mutable.add(symbol(form.children[1]))
            self.find_assignments(form.children)

    def check(self):
        self.body(self.source.forms, {}, None)

    def lookup(self, name, env):
        if name in env:
            return env[name]
        if name in self.mutable:
            return UNKNOWN
        signature = self.module.function_hint(name)
        return Value(frozenset({"f"}), signature) if signature else UNKNOWN

    def atom(self, form, env):
        text = form.text
        if text.startswith("@"):
            value = env.get(text[1:].removeprefix("$"))
            if value and value.parameter:
                self.module.parameter_references[form.start] = "@$" + value.parameter
            return UNKNOWN
        name = symbol(form)
        if name in env:
            value = env[name]
            if value.parameter:
                self.module.parameter_references[form.start] = "$" + value.parameter
            return value
        if text.startswith('"'):
            parameters = {key: value.parameter for key, value in env.items() if value.parameter}
            if parameters:
                self.module.template_parameters[form.start] = parameters
        if text.startswith(('"', ':')):
            return known("s")
        if text in {"nil", "null"}:
            return known("N")
        if text in {"true", "false"}:
            return known("B")
        if INT.fullmatch(text):
            return known("i")
        if FLOAT.fullmatch(text):
            return known("F")
        return self.lookup(name, env)

    def expect(self, form, value, code, label):
        wanted = known(code)
        if wanted.kinds and value.branches:
            for branch, result in value.branches:
                self.expect(branch, result, code, label)
            return
        if wanted.kinds and value.kinds and wanted.kinds.isdisjoint(value.kinds):
            actual = "/".join(LABELS[kind] for kind in sorted(value.kinds))
            self.source.fail_type(form, f"{label}: {LABELS[code]} 필요, {actual} 제공")

    def check_args(self, forms, values, signature, label):
        for i, (form, value, parameter) in enumerate(zip(forms, values, signature.parameters), 1):
            self.expect(form, value, parameter.code, f"{label} 인자 {i}")

    def body(self, forms, env, owner):
        value = known("N")
        for form in forms:
            next_value = self.expr(form, env, owner)
            if value != NEVER:
                value = next_value
        return value

    def bindings(self, form, env, stable=True):
        scope = dict(env)
        items = form.children
        if items and items[0].text == "[":
            pairs = [item.children for item in items]
        else:
            pairs = zip(items[::2], items[1::2])
        names = []
        for pair in pairs:
            if len(pair) != 2:
                continue
            binding, init = pair
            value = self.expr(init, scope, None)
            name = symbol(binding)
            names.append(name)
            scope[name] = (UNKNOWN if name in self.mutable
                           else Value(value.kinds, value.signature, branches=value.branches))
        if not stable:
            scope.update((name, UNKNOWN) for name in names)
        return scope

    def expr(self, form, env, owner):
        if form.text not in DELIMITERS:
            return self.atom(form, env)
        if form.text in {"[", "{"}:
            self.body(form.children, env, None)
            return known("v" if form.text == "[" else "m")
        if not form.children:
            return UNKNOWN
        head, *args = form.children
        op = head.text
        if op in {"ns", "import", "require", "export", "load", "defstruct", "defrecord"}:
            return UNKNOWN
        if op == "defn" and len(args) >= 2:
            signature = self.module.hinted_forms.get(form.start)
            scope = {}
            if signature:
                for parameter in signature.parameters:
                    value = known(parameter.code) if parameter.name not in self.mutable else UNKNOWN
                    scope[parameter.name] = Value(
                        value.kinds, parameter=parameter.native_name if parameter.name != "_" else None)
                forms = form.children[signature.body_index:]
                value = self.body(forms, scope, signature)
                self.expect(forms[-1], value, signature.result, f"{signature.name} 반환값")
            else:
                scope.update((symbol(p), UNKNOWN) for p in args[1].children)
                self.body(args[2:], scope, None)
            return known("f")
        if op in {"fn", "lambda"} and args:
            scope = dict(env)
            scope.update((symbol(p), UNKNOWN) for p in args[0].children)
            self.body(args[1:], scope, None)
            return known("f")
        if form.text == "#(":
            self.body(form.children, env, None)
            return known("f")
        if op in {"let", "loop"} and args:
            scope = self.bindings(args[0], env, stable=op == "let")
            return self.body(args[1:], scope, owner if op == "let" else None)
        if op in {"for", "doseq"} and args:
            self.body(args[1:], self.bindings(args[0], env, stable=False), None)
            return known("v") if op == "for" else UNKNOWN
        if op in {"if-let", "when-let"} and len(args) >= 2:
            scope = self.bindings(args[0], env)
            if op == "when-let":
                return join([(args[-1], self.body(args[1:], scope, None)), (form, known("N"))])
            return join([(args[1], self.expr(args[1], scope, None)),
                         (args[2], self.expr(args[2], scope, None)) if len(args) > 2
                         else (form, known("N"))])
        if op == "catch" and args:
            return self.body(args[1:], {**env, symbol(args[0]): UNKNOWN}, None)
        if op in {"define", "set!", "dotimes"} and args:
            if op == "set!":
                self.expr(args[0], env, None)
            if op == "dotimes" and len(args) >= 2:
                self.expr(args[1], env, None)
                self.body(args[2:], {**env, symbol(args[0]): UNKNOWN}, None)
            else:
                self.body(args[1:], env, None)
            return known("N") if op == "set!" else UNKNOWN
        if op in {"do", "begin"}:
            return self.body(args, env, owner)
        if op == "if" and len(args) in {2, 3}:
            self.expr(args[0], env, None)
            choices = [(arg, self.expr(arg, env, owner)) for arg in args[1:]]
            if len(args) == 2:
                choices.append((form, known("N")))
            if args[0].text in {"true", "false"}:
                choices = [choices[int(args[0].text == "false")]]
            return join(choices)
        if op in {"when", "unless"} and args:
            self.expr(args[0], env, None)
            body = (args[-1], self.body(args[1:], env, owner))
            if args[0].text in {"true", "false"}:
                return join([body] if (args[0].text == "true") == (op == "when")
                            else [(form, known("N"))])
            return join([body, (form, known("N"))])
        if op == "cond" and args:
            pairs = ([tuple(arg.children) for arg in args] if args[0].text == "["
                     else list(zip(args[::2], args[1::2])))
            choices = []
            default = False
            for pair in pairs:
                if len(pair) != 2:
                    return UNKNOWN
                test, branch = pair
                self.expr(test, env, None)
                value = self.expr(branch, env, owner)
                if not default and test.text != "false":
                    choices.append((branch, value))
                    default = test.text == "true"
            return join(choices + ([] if default else [(form, known("N"))]))
        if op == "case" and args:
            self.expr(args[0], env, None)
            clauses = args[1:]
            choices = []
            for test, branch in zip(clauses[::2], clauses[1::2]):
                self.expr(test, env, None)
                choices.append((branch, self.expr(branch, env, None)))
            choices.append((clauses[-1], self.expr(clauses[-1], env, None)) if len(clauses) % 2
                           else (form, known("N")))
            return join(choices)
        if op == "match" and args:
            self.expr(args[0], env, None)
            choices = []
            default = False
            for pattern, branch in zip(args[1::2], args[2::2]):
                parts = pattern.children if pattern.text == "[" else [pattern]
                scope = dict(env)
                scope.update((symbol(part), UNKNOWN) for part in parts if part.text.startswith("$"))
                value = self.expr(branch, scope, None)
                if not default:
                    choices.append((branch, value))
                    default = pattern.text == "_" or pattern.text.startswith("$")
            return join(choices + ([] if default else [(form, known("N"))]))
        if op == "try" and args:
            choices = [(args[0], self.expr(args[0], env, None))]
            catches = [form for form in args[1:] if form.head == "catch"]
            choices.extend((clause, self.expr(clause, env, None)) for clause in catches)
            for clause in args[1:]:
                if clause.head != "catch":
                    self.expr(clause, env, None)
            return join(choices + ([] if catches else [(form, known("N"))]))
        if op in {"recur", "throw"}:
            values = [self.expr(arg, env, None) for arg in args]
            if op == "recur" and owner and len(args) == len(owner.parameters):
                self.check_args(args, values, owner, f"{owner.name} recur")
            return NEVER
        target = self.expr(head, env, None)
        values = [self.expr(arg, env, None) for arg in args]
        if target.signature and len(args) == len(target.signature.parameters):
            self.check_args(args, values, target.signature, op)
            return known(target.signature.result)
        if op in env or op in self.module.declared:
            return UNKNOWN
        if op in BUILTIN_RESULTS:
            return known(BUILTIN_RESULTS[op])
        if op in {"+", "-", "*"} and len(values) >= 2:
            if op == "+" and any(value.kinds == frozenset({"s"}) for value in values):
                return known("s")
            if all(value.kinds and value.kinds <= NUMBER for value in values):
                return known("i") if all(value.kinds == known("i").kinds for value in values) else known("n")
        return UNKNOWN
