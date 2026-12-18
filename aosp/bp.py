"""Blueprint (Android.bp) reader: just enough of Soong to build AOSP's host libandroid_runtime with emcc.

It parses every Android.bp under a source root, resolves `defaults`, applies the `target`/`arch`
branches the wasm build selects, and answers per module: sources, flags, include dirs and deps.
It does not run Soong and does not pretend to: genrules and aconfig libraries are reported, and the
build supplies them (see build.py).
"""

import glob
import os
import re

# --------------------------------------------------------------------------------------------- parse


class Ref:
    def __init__(self, name):
        self.name = name

    def __repr__(self):
        return f"Ref({self.name})"


class Select:
    """`select(<condition>, { case: value, default: value })`: the build always takes `default`."""

    def __init__(self, cases):
        self.cases = cases


class Concat:
    def __init__(self, parts):
        self.parts = parts


_TOKEN = re.compile(
    r"""\s+|//[^\n]*|/\*.*?\*/
    |(?P<str>"(?:\\.|[^"\\])*"|`[^`]*`)
    |(?P<num>-?\d+)
    |(?P<ident>[A-Za-z_][A-Za-z0-9_.]*)
    |(?P<op>\+=|[{}\[\]:,=+()])""",
    re.S | re.X,
)


def _tokens(text):
    out, pos = [], 0
    while pos < len(text):
        m = _TOKEN.match(text, pos)
        if not m:
            raise SyntaxError(f"bad character {text[pos]!r} at {pos}")
        pos = m.end()
        kind = m.lastgroup
        if kind:
            out.append((kind, m.group(kind)))
    return out


class _Parser:
    def __init__(self, text, path):
        self.t = _tokens(text)
        self.i = 0
        self.path = path

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else (None, None)

    def take(self, value=None):
        tok = self.peek()
        if value is not None and tok[1] != value:
            raise SyntaxError(f"{self.path}: expected {value!r}, got {tok[1]!r} (token {self.i})")
        self.i += 1
        return tok

    def file(self):
        assigns, modules = [], []
        while self.peek()[0]:
            kind, val = self.take()
            if kind != "ident":
                raise SyntaxError(f"{self.path}: unexpected {val!r}")
            nxt = self.peek()[1]
            if nxt in ("=", "+="):
                self.take()
                assigns.append((val, nxt, self.expr()))
            elif nxt == "{":
                modules.append((val, self.map()))
            elif nxt == "(":  # old-style module(...) — not used by the projects we build
                self.take("(")
                depth = 1
                while depth:
                    v = self.take()[1]
                    depth += {"(": 1, ")": -1}.get(v, 0)
            else:
                raise SyntaxError(f"{self.path}: unexpected {nxt!r} after {val}")
        return assigns, modules

    def map(self):
        self.take("{")
        out = {}
        while self.peek()[1] != "}":
            kind, key = self.take()
            if kind == "str":
                key = _unquote(key)
            self.take(":") if self.peek()[1] == ":" else self.take("=")
            out[key] = self.expr()
            if self.peek()[1] == ",":
                self.take()
        self.take("}")
        return out

    def expr(self):
        parts = [self.atom()]
        while self.peek()[1] == "+":
            self.take()
            parts.append(self.atom())
        return parts[0] if len(parts) == 1 else Concat(parts)

    def atom(self):
        kind, val = self.peek()
        if val == "{":
            return self.map()
        if val == "[":
            self.take()
            items = []
            while self.peek()[1] != "]":
                items.append(self.expr())
                if self.peek()[1] == ",":
                    self.take()
            self.take("]")
            return items
        if val == "(":
            self.take()
            e = self.expr()
            self.take(")")
            return e
        self.take()
        if kind == "str":
            return _unquote(val)
        if kind == "num":
            return int(val)
        if val in ("true", "false"):
            return val == "true"
        if val == "select":
            return self.select()
        return Ref(val)

    def select(self):
        self.take("(")
        depth = 0
        # skip the condition: everything up to the comma at depth 0
        while True:
            v = self.take()[1]
            if v in "([{":
                depth += 1
            elif v in ")]}":
                depth -= 1
            elif v == "," and depth == 0:
                break
        self.take("{")
        cases = {}
        while self.peek()[1] != "}":
            # a case key may be a tuple, a string, `default`, `any @ x`, `unset`...
            key = []
            depth = 0
            while not (self.peek()[1] == ":" and depth == 0):
                v = self.take()[1]
                depth += {"(": 1, ")": -1}.get(v, 0)
                key.append(v)
            self.take(":")
            value = None if self.peek()[1] == "unset" and self.take() else self.expr()
            cases[" ".join(key)] = value
            if self.peek()[1] == ",":
                self.take()
        self.take("}")
        if self.peek()[1] == ",":
            self.take()
        self.take(")")
        return Select(cases)


def _unquote(s):
    if s.startswith("`"):
        return s[1:-1]
    return bytes(s[1:-1], "utf-8").decode("unicode_escape")


# ------------------------------------------------------------------------------------------- resolve

LIST_PROPS_APPEND = True


def merge(base, over):
    """Soong's property merge: lists append, maps merge, scalars are replaced."""
    if isinstance(base, dict) and isinstance(over, dict):
        out = dict(base)
        for k, v in over.items():
            out[k] = merge(out[k], v) if k in out else v
        return out
    if isinstance(base, list) and isinstance(over, list):
        return base + over
    return over


class Module:
    def __init__(self, kind, props, path):
        self.kind = kind
        self.props = props
        self.dir = os.path.dirname(path)
        self.name = props.get("name")


class Tree:
    def __init__(self, root, targets, excluded_dirs=(), extra_targets=None):
        self.root = root
        self.targets = targets  # e.g. ["host", "not_windows", "linux"]
        self.extra_targets = extra_targets or {}  # module -> more branches it takes (e.g. host_linux)
        self.modules = {}
        self.unparsed = []
        for path in glob.glob(os.path.join(root, "**", "Android.bp"), recursive=True):
            rel = os.path.relpath(path, root)
            if any(rel.startswith(d) for d in excluded_dirs):
                continue
            try:
                self._load(path)
            except Exception as e:  # a file we do not need may use syntax we skip
                self.unparsed.append((rel, str(e)[:160]))

    def _load(self, path):
        with open(path, encoding="utf-8") as f:
            assigns, modules = _Parser(f.read(), path).file()
        scope = {}
        for name, op, value in assigns:
            value = self._eval(value, scope)
            scope[name] = merge(scope[name], value) if op == "+=" and name in scope else value
        for kind, props in modules:
            props = self._eval(props, scope)
            m = Module(kind, props, path)
            if m.name and m.name not in self.modules:
                self.modules[m.name] = m

    def _eval(self, v, scope):
        if isinstance(v, Ref):
            return self._eval(scope.get(v.name, []), scope)
        if isinstance(v, Concat):
            parts = [self._eval(p, scope) for p in v.parts]
            out = parts[0]
            for p in parts[1:]:
                out = merge(out, p) if not isinstance(out, str) else out + p
            return out
        if isinstance(v, Select):
            return self._eval(v.cases.get("default", []), scope) if "default" in v.cases else []
        if isinstance(v, list):
            return [self._eval(x, scope) for x in v]
        if isinstance(v, dict):
            return {k: self._eval(x, scope) for k, x in v.items()}
        return v

    # A module's properties with its defaults merged in (defaults first) and the selected
    # target/arch/multilib branches applied — what Soong would hand the compiler for this host.
    def resolved(self, name, _seen=()):
        m = self.modules[name]
        props = {}
        for d in m.props.get("defaults", []):
            if d in self.modules and d not in _seen:
                props = merge(props, self.resolved(d, _seen + (name,)))
        props = merge(props, {k: v for k, v in m.props.items() if k != "defaults"})
        return self._select(props, self.targets + self.extra_targets.get(_seen[0] if _seen else name, []))

    def _select(self, props, targets=None):
        targets = targets or self.targets
        out = {k: v for k, v in props.items() if k not in ("target", "arch", "multilib", "static", "shared",
                                                           "host", "android", "product_variables",
                                                           "soong_config_variables", "apex_available")}
        for branch in ("static",):
            if isinstance(props.get(branch), dict):
                out = merge(out, self._select(props[branch], targets))
        target = props.get("target", {})
        for t in targets:
            if isinstance(target.get(t), dict):
                out = merge(out, self._select(target[t], targets))
        if isinstance(props.get("host"), dict):
            out = merge(out, self._select(props["host"], targets))
        multilib = props.get("multilib", {})
        for t in ("lib32",):
            if isinstance(multilib.get(t), dict):
                out = merge(out, self._select(multilib[t], targets))
        return out
