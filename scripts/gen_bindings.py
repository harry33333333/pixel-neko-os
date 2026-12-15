#!/usr/bin/env python3
"""Neko Browse v3 IDL -> QuickJS binding generator.

Reads the authored *.nidl files under apps/browser/js/idl/ (a compact,
project-specific interface description language - not copied from WHATWG IDL)
and emits:

  apps/browser/js/bindings/neko_bindings_generated.h
      interface/attribute/method enum ids + per-file dispatch ranges
  apps/browser/js/bindings/neko_bindings_generated.c
      interface descriptors (prototype parent, class kind, constructibility,
      attributes with read-only flags, method names/lengths, constants)

The hand-written binding layer (js/bindings_core.c, js/dom_bindings.c,
js/web_apis.c, ...) registers QuickJS classes/prototypes/accessors/methods by
walking these descriptors, so the IDL is the single source of truth for which
properties/methods exist and how the prototype chain is wired.

NIDL grammar (one construct per line, ';' terminated, '//' comments):

  interface Name [: Parent] {
    const <type> CONSTANT = <number>;
    constructor(<args>);
    [readonly] attribute <type> name;
    <return-type> method(<args>);
  };

  <args> ::= [<arg> [',' <arg>]*]
  <arg>  ::= ['optional'] <type> ['...'] <name> ['=' <default>]

  <type> ::= 'any' | 'object' | 'undefined' | 'void' | 'boolean' |
             'byte' | 'octet' | 'short' | 'unsigned short' | 'long' |
             'unsigned long' | 'long long' | 'unsigned long long' |
             'float' | 'double' | 'DOMString' | 'USVString' | 'ByteString' |
             'ArrayBuffer' | 'Uint8Array' | 'sequence' '<' <type> '>' |
             'Promise' '<' <type> '>' | <interface-name>
             with an optional trailing '?' for nullable types.
"""
from __future__ import annotations

import argparse
import sys
from dataclasses import dataclass, field
from pathlib import Path

PRIMITIVES = {
    "any", "object", "undefined", "void", "boolean",
    "byte", "octet", "short", "unsigned short", "long", "unsigned long",
    "long long", "unsigned long long", "float", "double",
    "DOMString", "USVString", "ByteString", "ArrayBuffer", "Uint8Array",
    "BigInt",
}


@dataclass
class Type:
    name: str
    nullable: bool = False
    args: list["Type"] = field(default_factory=list)

    def __str__(self) -> str:
        base = self.name
        if self.args:
            base += "<" + ", ".join(str(a) for a in self.args) + ">"
        if self.nullable:
            base += "?"
        return base


@dataclass
class Arg:
    name: str
    type: Type
    optional: bool = False
    variadic: bool = False
    default: str | None = None


@dataclass
class Attr:
    name: str
    type: Type
    readonly: bool


@dataclass
class Method:
    name: str
    return_type: Type
    args: list[Arg]
    is_constructor: bool = False

    def length(self) -> int:
        n = 0
        for a in self.args:
            if a.optional or a.variadic:
                break
            n += 1
        return n


@dataclass
class Interface:
    name: str
    parent: str | None
    group: str
    source_file: str
    line: int
    attrs: list[Attr] = field(default_factory=list)
    methods: list[Method] = field(default_factory=list)
    constants: list[tuple[Type, str, str]] = field(default_factory=list)
    constructors: list[Method] = field(default_factory=list)

    @property
    def constructible(self) -> bool:
        return bool(self.constructors)

    @property
    def ctor_length(self) -> int:
        return max((c.length() for c in self.constructors), default=0)


# ---------------------------------------------------------------------------
# tokenizer / parser
# ---------------------------------------------------------------------------

PUNCT = set("{}()<>?,;:=[]")


class Token:
    __slots__ = ("kind", "value", "line")

    def __init__(self, kind: str, value: str, line: int):
        self.kind = kind  # 'ident' | 'number' | 'string' | 'punct' | 'eof'
        self.value = value
        self.line = line

    def __repr__(self) -> str:
        return f"{self.kind}:{self.value}@{self.line}"


def tokenize(text: str, filename: str) -> list[Token]:
    toks: list[Token] = []
    i, n, line = 0, len(text), 1
    while i < n:
        c = text[i]
        if c in " \t\r":
            i += 1
            continue
        if c == "\n":
            line += 1
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            if j < 0:
                raise SyntaxError(f"{filename}:{line}: unterminated comment")
            line += text.count("\n", i, j + 2)
            i = j + 2
            continue
        if c == '"' or c == "'":
            j = i + 1
            buf = []
            while j < n and text[j] != c:
                if text[j] == "\\" and j + 1 < n:
                    buf.append(text[j + 1])
                    j += 2
                else:
                    buf.append(text[j])
                    j += 1
            if j >= n:
                raise SyntaxError(f"{filename}:{line}: unterminated string")
            toks.append(Token("string", "".join(buf), line))
            i = j + 1
            continue
        if c.isdigit() or (c == "-" and i + 1 < n and text[i + 1].isdigit()):
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] in ".x_+-"):
                if text[j] in "+-" and text[j - 1] not in "eE":
                    break
                j += 1
            toks.append(Token("number", text[i:j], line))
            i = j
            continue
        if c.isalpha() or c == "_":
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            toks.append(Token("ident", text[i:j], line))
            i = j
            continue
        if text.startswith("...", i):
            toks.append(Token("punct", "...", line))
            i += 3
            continue
        if c in PUNCT:
            toks.append(Token("punct", c, line))
            i += 1
            continue
        raise SyntaxError(f"{filename}:{line}: unexpected character {c!r}")
    toks.append(Token("eof", "", line))
    return toks


class Parser:
    def __init__(self, toks: list[Token], filename: str, group: str):
        self.toks = toks
        self.pos = 0
        self.filename = filename
        self.group = group
        self.interfaces: list[Interface] = []

    def error(self, msg: str, tok: Token | None = None):
        t = tok or self.peek()
        raise SyntaxError(f"{self.filename}:{t.line}: {msg} (at {t.value!r})")

    def peek(self, off: int = 0) -> Token:
        return self.toks[min(self.pos + off, len(self.toks) - 1)]

    def next(self) -> Token:
        t = self.peek()
        self.pos += 1
        return t

    def accept(self, value: str) -> bool:
        if self.peek().value == value:
            self.pos += 1
            return True
        return False

    def expect(self, value: str) -> Token:
        t = self.peek()
        if t.value != value:
            self.error(f"expected {value!r}", t)
        self.pos += 1
        return t

    def expect_ident(self, what: str = "identifier") -> str:
        t = self.peek()
        if t.kind != "ident":
            self.error(f"expected {what}", t)
        self.pos += 1
        return t.value

    # -- types -------------------------------------------------------------
    def parse_type(self) -> Type:
        first = self.expect_ident("type")
        if first == "unsigned":
            second = self.expect_ident("type")
            if second == "long":
                if self.peek().value == "long":
                    self.pos += 1
                    name = "unsigned long long"
                else:
                    name = "unsigned long"
            elif second == "short":
                name = "unsigned short"
            else:
                self.error("bad unsigned type", self.peek(-1))
            ty = Type(name)
        elif first == "long":
            if self.peek().value == "long":
                self.pos += 1
                ty = Type("long long")
            else:
                ty = Type("long")
        elif first in ("sequence", "Promise", "FrozenArray"):
            self.expect("<")
            inner = self.parse_type()
            self.expect(">")
            ty = Type(first, args=[inner])
        else:
            ty = Type(first)
        if self.accept("?"):
            ty.nullable = True
        return ty

    def parse_default(self) -> str:
        t = self.peek()
        if t.value in ("{", "["):
            open_c, close_c = ("{", "}") if t.value == "{" else ("[", "]")
            depth = 0
            parts = []
            while True:
                tok = self.next()
                if tok.kind == "eof":
                    self.error("unterminated default value", tok)
                parts.append(tok.value)
                if tok.value == open_c:
                    depth += 1
                elif tok.value == close_c:
                    depth -= 1
                    if depth == 0:
                        break
            return "".join(parts)
        tok = self.next()
        if tok.kind in ("string", "number", "ident"):
            return tok.value
        self.error("bad default value", tok)

    def parse_args(self) -> list[Arg]:
        args: list[Arg] = []
        self.expect("(")
        if self.accept(")"):
            return args
        while True:
            optional = False
            if self.peek().kind == "ident" and self.peek().value == "optional":
                self.pos += 1
                optional = True
            ty = self.parse_type()
            variadic = self.accept("...")
            name = self.expect_ident("argument name")
            default = None
            if self.accept("="):
                default = self.parse_default()
                optional = True
            args.append(Arg(name, ty, optional, variadic, default))
            if self.accept(","):
                continue
            self.expect(")")
            break
        return args

    # -- top level ---------------------------------------------------------
    def parse(self):
        while self.peek().kind != "eof":
            if not (self.peek().kind == "ident" and self.peek().value == "interface"):
                self.error("expected 'interface'")
            self.pos += 1
            name_tok = self.peek()
            name = self.expect_ident("interface name")
            parent = None
            if self.accept(":"):
                parent = self.expect_ident("parent interface")
            iface = Interface(name, parent, self.group, self.filename, name_tok.line)
            self.expect("{")
            while not self.accept("}"):
                self.parse_member(iface)
            self.accept(";")
            self.interfaces.append(iface)

    def parse_member(self, iface: Interface):
        tok = self.peek()
        if tok.kind != "ident":
            self.error("expected member", tok)
        if tok.value == "const":
            self.pos += 1
            ty = self.parse_type()
            name = self.expect_ident("constant name")
            self.expect("=")
            val = self.next()
            if val.kind != "number":
                self.error("constant must be numeric", val)
            self.expect(";")
            if any(c[1] == name for c in iface.constants):
                self.error(f"duplicate constant {name}", tok)
            iface.constants.append((ty, name, val.value))
            return
        if tok.value == "constructor":
            self.pos += 1
            args = self.parse_args()
            self.expect(";")
            iface.constructors.append(Method("constructor", Type("undefined"), args, True))
            return
        readonly = False
        if tok.value == "readonly":
            self.pos += 1
            readonly = True
            tok = self.peek()
        if tok.kind == "ident" and tok.value == "attribute":
            self.pos += 1
            ty = self.parse_type()
            name = self.expect_ident("attribute name")
            self.expect(";")
            if any(a.name == name for a in iface.attrs):
                self.error(f"duplicate attribute {name}", tok)
            iface.attrs.append(Attr(name, ty, readonly))
            return
        if readonly:
            self.error("expected 'attribute' after 'readonly'", self.peek())
        if tok.value == "static":
            self.error("static members are not supported by NIDL", tok)
        ret = self.parse_type()
        name = self.expect_ident("method name")
        args = self.parse_args()
        self.expect(";")
        if any(m.name == name for m in iface.methods):
            self.error(f"duplicate method {name}", tok)
        iface.methods.append(Method(name, ret, args))


# ---------------------------------------------------------------------------
# validation / ordering
# ---------------------------------------------------------------------------

def load_interfaces(idl_dir: Path) -> tuple[list[Interface], list[str], dict[str, str]]:
    files = sorted(idl_dir.glob("*.nidl"))
    if not files:
        raise SystemExit(f"no .nidl files found in {idl_dir}")
    interfaces: list[Interface] = []
    groups: list[str] = []
    for f in files:
        group = f.stem
        if group[0].isdigit() and "_" in group:
            group = group.split("_", 1)[1]
        groups.append(group)
        text = f.read_text(encoding="utf-8")
        p = Parser(tokenize(text, f.name), f.name, group)
        p.parse()
        for iface in p.interfaces:
            if any(i.name == iface.name for i in interfaces):
                raise SystemExit(f"{f.name}:{iface.line}: duplicate interface {iface.name}")
            interfaces.append(iface)

    by_name = {i.name: i for i in interfaces}
    prims_nongeneric = PRIMITIVES

    def check_type(ty: Type, ctx: str, owner: Interface):
        if ty.name in ("sequence", "Promise", "FrozenArray"):
            if len(ty.args) != 1:
                raise SystemExit(f"{owner.source_file}: {ctx}: {ty.name} needs one type argument")
            check_type(ty.args[0], ctx, owner)
            return
        if ty.name in prims_nongeneric or ty.name in by_name:
            return
        raise SystemExit(
            f"{owner.source_file}: {ctx}: unknown type {ty.name!r} "
            f"(declare the interface in a .nidl or use a primitive)")

    for iface in interfaces:
        if iface.parent is not None and iface.parent not in by_name:
            raise SystemExit(f"{iface.source_file}:{iface.line}: unknown parent {iface.parent}")
        for a in iface.attrs:
            check_type(a.type, f"attribute {iface.name}.{a.name}", iface)
            if a.readonly and False:
                pass
            if a.name in ("prototype", "constructor", "__proto__", "length") and iface.name not in (
                    "HTMLCollection", "NodeList", "DOMTokenList", "NamedNodeMap",
                    "CSSStyleDeclaration", "HTMLSelectElement", "HTMLFormElement", "Storage"):
                # 'length' etc. are legitimate on those concrete interfaces; guard only
                # truly magic names.
                if a.name in ("prototype", "constructor", "__proto__"):
                    raise SystemExit(f"{iface.source_file}: attribute name {a.name} is reserved")
        for m in iface.methods:
            check_type(m.return_type, f"method {iface.name}.{m.name}", iface)
            for arg in m.args:
                check_type(arg.type, f"method {iface.name}.{m.name} arg {arg.name}", iface)
            if m.name in ("prototype", "constructor"):
                raise SystemExit(f"{iface.source_file}: method name {m.name} is reserved")
        for c in iface.constructors:
            for arg in c.args:
                check_type(arg.type, f"constructor {iface.name} arg {arg.name}", iface)
        for (ty, name, _val) in iface.constants:
            check_type(ty, f"constant {iface.name}.{name}", iface)
        # duplicate member names across attrs/methods/constants
        seen: set[str] = set()
        for nm in [a.name for a in iface.attrs] + [m.name for m in iface.methods] + \
                  [c[1] for c in iface.constants]:
            if nm in seen:
                raise SystemExit(f"{iface.source_file}:{iface.line}: duplicate member {iface.name}.{nm}")
            seen.add(nm)

    # Topological order within each group (parents before children), keeping
    # the authored order otherwise.  Parent interfaces must live in the same
    # or an earlier group so groups stay contiguous for dispatch ranges.
    group_index = {g: i for i, g in enumerate(groups)}
    final: list[Interface] = []
    for g in groups:
        members = [i for i in interfaces if i.group == g]
        pending = list(members)
        emitted: set[str] = set()
        emitted_global = {i.name for i in final}
        while pending:
            progressed = False
            for iface in list(pending):
                if iface.parent is None or iface.parent in emitted:
                    pending.remove(iface)
                    emitted.add(iface.name)
                    final.append(iface)
                    progressed = True
                elif iface.parent not in by_name:
                    raise SystemExit(f"unknown parent {iface.parent}")
                elif group_index[by_name[iface.parent].group] > group_index[g]:
                    raise SystemExit(
                        f"{iface.source_file}:{iface.line}: parent {iface.parent} is declared "
                        f"in a later NIDL file; reorder files or move the interface")
                elif iface.parent in emitted_global and by_name[iface.parent].group != g:
                    pending.remove(iface)
                    emitted.add(iface.name)
                    final.append(iface)
                    progressed = True
            if not progressed:
                raise SystemExit(f"cyclic or unresolvable inheritance among: "
                                 + ", ".join(i.name for i in pending))

    group_of = {i.name: i.group for i in final}
    return final, groups, group_of


def kind_of(iface: Interface, by_name: dict[str, Interface]) -> str:
    cur: Interface | None = iface
    seen = set()
    while cur is not None:
        if cur.name == "Node":
            return "NEKO_KIND_NODE"
        if cur.name == "Event":
            return "NEKO_KIND_EVENT"
        if cur.name in seen:
            break
        seen.add(cur.name)
        cur = by_name.get(cur.parent) if cur.parent else None
    return "NEKO_KIND_OTHER"


def generate(final: list[Interface], groups: list[str], out_dir: Path):
    by_name = {i.name: i for i in final}
    out_dir.mkdir(parents=True, exist_ok=True)

    attr_ids: list[tuple[Interface, Attr, int]] = []
    method_ids: list[tuple[Interface, Method, int]] = []
    for iface in final:
        for a in iface.attrs:
            attr_ids.append((iface, a, len(attr_ids)))
        for m in iface.methods:
            method_ids.append((iface, m, len(method_ids)))
    if not attr_ids:
        raise SystemExit("no attributes found in IDL")
    if not method_ids:
        raise SystemExit("no methods found in IDL")

    # ---------------- header ----------------
    h: list[str] = []
    h.append("/* Generated by scripts/gen_bindings.py from apps/browser/js/idl/*.nidl.")
    h.append(" * DO NOT EDIT - edit the .nidl sources and re-run the generator. */")
    h.append("#ifndef NEKO_BINDINGS_GENERATED_H")
    h.append("#define NEKO_BINDINGS_GENERATED_H")
    h.append("")
    h.append("enum neko_iface_id {")
    for idx, iface in enumerate(final):
        h.append(f"    NEKO_IF_{iface.name} = {idx},")
    h.append(f"    NEKO_IF_COUNT = {len(final)}")
    h.append("};")
    h.append("")
    h.append("enum neko_attr_id {")
    for _iface, a, idx in attr_ids:
        h.append(f"    NEKO_ATTR_{_iface.name}_{a.name} = {idx},")
    h.append(f"    NEKO_ATTR_COUNT = {len(attr_ids)}")
    h.append("};")
    h.append("")
    h.append("enum neko_method_id {")
    for _iface, m, idx in method_ids:
        h.append(f"    NEKO_M_{_iface.name}_{m.name} = {idx},")
    h.append(f"    NEKO_M_COUNT = {len(method_ids)}")
    h.append("};")
    h.append("")
    # per-group dispatch ranges (attributes and methods)
    for g in groups:
        ga = [(i, a) for (i, a, _idx) in attr_ids if i.group == g]
        gm = [(i, m) for (i, m, _idx) in method_ids if i.group == g]
        if ga:
            h.append(f"#define NEKO_ATTR_FIRST_{g} NEKO_ATTR_{ga[0][0].name}_{ga[0][1].name}")
            h.append(f"#define NEKO_ATTR_LAST_{g} NEKO_ATTR_{ga[-1][0].name}_{ga[-1][1].name}")
        if gm:
            h.append(f"#define NEKO_M_FIRST_{g} NEKO_M_{gm[0][0].name}_{gm[0][1].name}")
            h.append(f"#define NEKO_M_LAST_{g} NEKO_M_{gm[-1][0].name}_{gm[-1][1].name}")
    h.append("")
    h.append("#endif /* NEKO_BINDINGS_GENERATED_H */")
    (out_dir / "neko_bindings_generated.h").write_text("\n".join(h) + "\n", encoding="utf-8")

    # ---------------- source ----------------
    c: list[str] = []
    c.append("/* Generated by scripts/gen_bindings.py from apps/browser/js/idl/*.nidl.")
    c.append(" * DO NOT EDIT - edit the .nidl sources and re-run the generator. */")
    c.append('#include "../neko_js_internal.h"')
    c.append("")
    for idx, iface in enumerate(final):
        if iface.attrs:
            c.append(f"static const neko_attr_def_t neko_attrs_{idx}[] = {{")
            for a in iface.attrs:
                c.append("    { \"%s\", NEKO_ATTR_%s_%s, %d, %d, %d }," % (
                    a.name, iface.name, a.name,
                    1 if a.readonly else 0,
                    1, 0 if a.readonly else 1))
            c.append("};")
        if iface.methods:
            c.append(f"static const neko_method_def_t neko_methods_{idx}[] = {{")
            for m in iface.methods:
                c.append("    { \"%s\", NEKO_M_%s_%s, %d }," % (
                    m.name, iface.name, m.name, m.length()))
            c.append("};")
        if iface.constants:
            c.append(f"static const neko_const_def_t neko_consts_{idx}[] = {{")
            for (_ty, name, val) in iface.constants:
                c.append("    { \"%s\", %s }," % (name, val))
            c.append("};")
    c.append("")
    c.append("const neko_iface_def_t neko_iface_defs[NEKO_IF_COUNT] = {")
    for idx, iface in enumerate(final):
        parent = "NEKO_IF_" + iface.parent if iface.parent else "-1"
        c.append(f"    [NEKO_IF_{iface.name}] = {{")
        c.append(f"        .name = \"{iface.name}\",")
        c.append(f"        .group = \"{iface.group}\",")
        c.append(f"        .parent = {parent},")
        c.append(f"        .kind = {kind_of(iface, by_name)},")
        c.append(f"        .constructible = {1 if iface.constructible else 0},")
        c.append(f"        .ctor_length = {iface.ctor_length},")
        for field_name, arr, items in (
                ("attrs", "neko_attrs_", iface.attrs),
                ("methods", "neko_methods_", iface.methods),
                ("consts", "neko_consts_", iface.constants)):
            if items:
                count = len(items)
                c.append(f"        .{field_name} = {arr}{idx},")
                c.append(f"        .{field_name[:-1] if field_name != 'consts' else 'const'}_count = {count},")
            else:
                c.append(f"        .{field_name} = NULL,")
                c.append(f"        .{field_name[:-1] if field_name != 'consts' else 'const'}_count = 0,")
        c.append("    },")
    c.append("};")
    c.append("")
    (out_dir / "neko_bindings_generated.c").write_text("\n".join(c) + "\n", encoding="utf-8")

    return len(final), len(attr_ids), len(method_ids)


def main(argv: list[str]) -> int:
    here = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description="Generate QuickJS DOM bindings from NIDL")
    ap.add_argument("--idl-dir", type=Path, default=here / "apps/browser/js/idl")
    ap.add_argument("--out-dir", type=Path, default=here / "apps/browser/js/bindings")
    args = ap.parse_args(argv)

    final, groups, _group_of = load_interfaces(args.idl_dir)
    nif, nattr, nmeth = generate(final, groups, args.out_dir)
    print(f"gen_bindings: {nif} interfaces, {nattr} attributes, {nmeth} methods "
          f"({len(groups)} groups) -> {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
