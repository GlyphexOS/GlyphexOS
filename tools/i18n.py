#!/usr/bin/env python3
"""Translations: mark texts in Lua code, collect them, keep the catalogs in step.

  tools/i18n.py mark FILE.lua ...        wrap user-visible texts in tr()/trf()/trn()
                                         (a first pass for old code: read the diff)
  tools/i18n.py template [DIR ...]       collect the texts of packages or of the system
                                         into locale/template.pot
  tools/i18n.py update [DIR ...]         template, then bring every locale/<lang>.po in step
                                         (new texts empty, vanished ones removed)
  tools/i18n.py todo LANG [DIR ...]      texts without a translation, one per line
  tools/i18n.py fill LANG FILE [DIR ...] add translations from FILE (lines "english<TAB>translation",
                                         plural forms separated by " | ")
  tools/i18n.py stats [DIR ...]
  tools/i18n.py missing [DIR ...]        list texts some language lacks; exit status 1 if there are any

DIR: a package folder (with manifest.ini); without one, the system: the Lua
toolkit, the built-in packages and the C code, in rootfs/usr/share/glyphex/locale.
See docs/sdk/translations.md.
"""
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# ---------------------------------------------------------------- Lua scanner and parser

TOK = re.compile(r'''
  (?P<ws>\s+)
 |(?P<com>--\[(?P<ceq>=*)\[.*?\](?P=ceq)\]|--[^\n]*)
 |(?P<long>\[(?P<leq>=*)\[.*?\](?P=leq)\])
 |(?P<str>"(?:\\.|\\\n|[^"\\\n])*"|'(?:\\.|\\\n|[^'\\\n])*')
 |(?P<num>0[xX][0-9a-fA-F.]+(?:[pP][+-]?\d+)?|\d+\.?\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?)
 |(?P<name>[A-Za-z_]\w*)
 |(?P<op>\.\.\.|\.\.|==|~=|<=|>=|<<|>>|//|::|[-+*/%^#&~|<>=(){}\[\];:,.])
''', re.X | re.S)
KW = set("and break do else elseif end false for function goto if in local nil not or repeat return then true until while".split())


class T:
    __slots__ = ("k", "v", "a", "b")

    def __init__(s, k, v, a, b):
        s.k, s.v, s.a, s.b = k, v, a, b


def lex(src):
    out, i = [], 0
    if src.startswith("#"):
        i = src.index("\n")
    while i < len(src):
        m = TOK.match(src, i)
        if not m:
            raise SyntaxError(f"bad character at {src.count(chr(10), 0, i) + 1}: {src[i:i + 20]!r}")
        for g in ("ws", "com", "long", "str", "num", "name", "op"):
            if m.group(g) is not None:
                k = g
                break
        if k not in ("ws", "com"):
            if k == "name" and m.group() in KW:
                k = "kw"
            out.append(T(k, m.group(), i, m.end()))
        i = m.end()
    out.append(T("eof", "", len(src), len(src)))
    return out


class N:
    """kind, start, end, and fields"""

    def __init__(s, kind, a, b, **kw):
        s.kind, s.a, s.b = kind, a, b
        s.__dict__.update(kw)


BIN = {"or": (1, 1), "and": (2, 2), "<": (3, 3), ">": (3, 3), "<=": (3, 3), ">=": (3, 3), "~=": (3, 3), "==": (3, 3),
       "|": (4, 4), "~": (5, 5), "&": (6, 6), "<<": (7, 7), ">>": (7, 7), "..": (9, 8), "+": (10, 10), "-": (10, 10),
       "*": (11, 11), "/": (11, 11), "//": (11, 11), "%": (11, 11), "^": (14, 13)}


class Parser:
    def __init__(s, src):
        s.src, s.t, s.i = src, lex(src), 0

    @property
    def c(s):
        return s.t[s.i]

    def nx(s):
        s.i += 1
        return s.t[s.i - 1]

    def is_(s, v):
        return s.c.v == v and s.c.k in ("op", "kw")

    def acc(s, v):
        if s.is_(v):
            return s.nx()

    def exp(s, v):
        if not s.is_(v):
            line = s.src.count("\n", 0, s.c.a) + 1
            raise SyntaxError(f"line {line}: expected {v}, got {s.c.v!r}")
        return s.nx()

    def block(s, *ends):
        out = []
        while s.c.k != "eof" and not (s.c.k == "kw" and s.c.v in ends):
            if s.acc(";"):
                continue
            if s.is_("return"):
                s.nx()
                if not (s.c.k == "eof" or s.is_(";") or (s.c.k == "kw" and s.c.v in ends)):
                    out += s.exprs()
                s.acc(";")
                continue
            out += s.stat()
        return out

    def exprs(s):
        l = [s.expr()]
        while s.acc(","):
            l.append(s.expr())
        return l

    def funcbody(s):
        s.exp("(")
        while not s.acc(")"):
            s.nx()
        b = s.block("end")
        s.exp("end")
        return b

    def stat(s):
        if s.acc("::"):
            s.nx(); s.exp("::"); return []
        if s.c.k == "kw":
            v = s.c.v
            if v == "if":
                s.nx(); o = [s.expr()]; s.exp("then"); o += s.block("elseif", "else", "end")
                while True:
                    if s.acc("elseif"):
                        o.append(s.expr()); s.exp("then"); o += s.block("elseif", "else", "end")
                    elif s.acc("else"):
                        o += s.block("end")
                    else:
                        s.exp("end"); return o
            if v == "while":
                s.nx(); o = [s.expr()]; s.exp("do"); o += s.block("end"); s.exp("end"); return o
            if v == "do":
                s.nx(); o = s.block("end"); s.exp("end"); return o
            if v == "for":
                s.nx()
                while not (s.is_("=") or s.is_("in")):
                    s.nx()
                s.nx(); o = s.exprs(); s.exp("do"); o += s.block("end"); s.exp("end"); return o
            if v == "repeat":
                s.nx(); o = s.block("until"); s.exp("until"); o.append(s.expr()); return o
            if v == "function":
                s.nx()
                while not s.is_("("):
                    s.nx()
                return s.funcbody()
            if v == "local":
                s.nx()
                if s.acc("function"):
                    s.nx(); return s.funcbody()
                while True:
                    s.nx()
                    if s.acc("<"):
                        s.nx(); s.exp(">")
                    if not s.acc(","):
                        break
                return s.exprs() if s.acc("=") else []
            if v in ("break",):
                s.nx(); return []
            if v == "goto":
                s.nx(); s.nx(); return []
        o = [s.suffixed()]
        while s.acc(","):
            o.append(s.suffixed())
        if s.acc("="):
            o += s.exprs()
        return o

    def args(s):
        if s.c.k in ("str", "long"):
            t = s.nx(); return [N("str", t.a, t.b, v=t.v)]
        if s.is_("{"):
            return [s.table()]
        s.exp("(")
        l = [] if s.is_(")") else s.exprs()
        s.exp(")")
        return l

    def suffixed(s):
        t = s.c
        if s.acc("("):
            e = s.expr(); r = s.exp(")")
            n = N("paren", t.a, r.b, e=e)
        elif t.k == "name":
            s.nx(); n = N("name", t.a, t.b, v=t.v)
        else:
            line = s.src.count("\n", 0, t.a) + 1
            raise SyntaxError(f"line {line}: unexpected {t.v!r}")
        while True:
            if s.acc("."):
                m = s.nx(); n = N("dot", n.a, m.b, e=n, f=m.v)
            elif s.is_("["):
                s.nx(); k = s.expr(); r = s.exp("]"); n = N("index", n.a, r.b, e=n, key=k)
            elif s.acc(":"):
                m = s.nx(); a = s.args(); n = N("call", n.a, s.t[s.i - 1].b, e=N("dot", n.a, m.b, e=n, f=m.v, method=True), args=a)
            elif s.is_("(") or s.is_("{") or s.c.k in ("str", "long"):
                a = s.args(); n = N("call", n.a, s.t[s.i - 1].b, e=n, args=a)
            else:
                return n

    def table(s):
        a = s.exp("{"); f = []
        while not s.is_("}"):
            if s.is_("["):
                s.nx(); k = s.expr(); s.exp("]"); s.exp("="); f.append((None, k, s.expr()))
            elif s.c.k == "name" and s.t[s.i + 1].v == "=" and s.t[s.i + 1].k == "op":
                k = s.nx().v; s.nx(); f.append((k, None, s.expr()))
            else:
                f.append((None, None, s.expr()))
            if not (s.acc(",") or s.acc(";")):
                break
        b = s.exp("}")
        return N("table", a.a, b.b, f=f)

    def simple(s):
        t = s.c
        if t.k in ("str", "long"):
            s.nx(); n = N("str", t.a, t.b, v=t.v); return n
        if t.k == "num" or (t.k == "kw" and t.v in ("nil", "true", "false")) or s.is_("..."):
            s.nx(); return N("atom", t.a, t.b)
        if s.is_("{"):
            return s.table()
        if s.acc("function"):
            b = s.funcbody(); return N("func", t.a, s.t[s.i - 1].b, body=b)
        return s.suffixed()

    def expr(s, lim=0):
        t = s.c
        if (t.k == "kw" and t.v == "not") or (t.k == "op" and t.v in "-#~" and t.v):
            s.nx(); e = s.expr(12); l = N("un", t.a, e.b, e=e)
        else:
            l = s.simple()
        while s.c.v in BIN and s.c.k in ("op", "kw") and BIN[s.c.v][0] > lim:
            op = s.nx().v
            r = s.expr(BIN[op][1])
            l = N("bin", l.a, r.b, op=op, l=l, r=r)
        return l


# ---------------------------------------------------------------- mark

NOT_TEXT_FN = re.compile(r"^(gx\.log|gx\.warn|print|error|assert|require|load|type|select|rawget|pcall|xpcall|ipairs|pairs|tonumber|"
                         r"string\.(match|find|gsub|gmatch|rep|byte)|utf8\..*|io\..*|os\..*|gx\.fs\..*|gx\.settings\..*|gx\.image\..*|gx\.font\..*|"
                         r"gx\.net\..*|gx\.packages\..*|gx\.books\..*|gx\.doc\..*|gx\.xml\..*|gx\.system\..*|gx\.package\..*|gx\.storage\..*|"
                         r"gx\.update\..*|gx\.gray\..*|S\.refresh.*|gx\.screen\.refresh.*|ui\.request_refresh|ui\.icon|ui\.draw_icon|A\.icon|log|warn|"
                         r"json\..*|tr|trf|trn|gx\.i18n\..*|table\.(insert|remove|sort)__|setmetatable|.*\.log|.*\.warn)$")
NOT_TEXT_METHOD = {"match", "find", "gsub", "gmatch", "sub", "byte", "rep", "redraw", "header", "prepare", "exec", "query"}
NOT_TEXT_KEY = {"icon", "id", "kind", "type", "key", "view", "style", "align", "valign", "path", "file", "section_id", "url", "method",
                "content_type", "action", "font", "mode", "cat", "ext", "re", "pattern", "op", "format", "what", "unit_id", "user_agent"}
TEXT_KEY = {"label", "title", "sub", "subtitle", "text", "placeholder", "hint", "ok", "cancel", "empty", "right", "done_label", "help", "name_label", "note"}


def value(tok):
    if tok[0] in "\"'":
        s = tok[1:-1]

        def esc(m):
            c = m.group(1)
            if c == "n": return "\n"
            if c == "t": return "\t"
            if c.startswith("u{"): return chr(int(c[2:-1], 16))
            if c.startswith("x"): return bytes([int(c[1:], 16)]).decode("latin-1")
            if c.isdigit(): return chr(int(c))
            return c
        return re.sub(r"\\(u\{[0-9a-fA-F]+\}|x[0-9a-fA-F]{2}|\d{1,3}|.)", esc, s, flags=re.S)
    m = re.match(r"\[(=*)\[\n?(.*)\]\1\]$", tok, re.S)
    return m.group(2)


def quote(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t") + '"'


NOT_TEXT = re.compile(r"^\s*(query|mutation|subscription)\b.*\{|^Mozilla/|^[1-3A-Z][A-Z]{2} \d+:\d+|\{_eq:|\$\w+: |^Bearer |^\w+:\w+:\w+ |^# |"
                      r"^id title |^<[a-z?!]|^[A-Za-z-]+: [a-z]+/[a-z]|^(Bing|Darby|Geneva|Luther|Byz|Mojeek|Startpage|DuckDuckGo|JavaScript|"
                      r"King James Version|Wikipedia|GlyphexOS|Wi-Fi|OK)$", re.S)


def texty(v, strong):
    if not re.search(r"[A-Za-z]{2}", v) or NOT_TEXT.search(v):
        return False
    if re.search(r"^[\w.-]+[/\\][\w./\\-]*$|^https?:|^pkg:|^app:|^system:|^[a-z]+://|\.(png|lua|ini|json|txt|xml|db)$|^\.?/|%[a-z]$^", v):
        return False
    if re.match(r"^[a-z0-9_.:@%-]+$", v):
        return strong and not re.search(r"[_.:@]", v) and len(v) > 2
    if re.match(r"^[A-Z0-9_]+$", v) and not strong:
        return False
    if strong:
        return True
    if re.match(r"^[A-Z][a-z]", v):
        return True
    return bool(re.search(r"[A-Za-z]{2,}", v) and " " in v) or "…" in v


def fn_name(src, e):
    return re.sub(r"\s", "", src[e.a:e.b]) if e.kind in ("name", "dot") else ""


class Marker:
    def __init__(s, src):
        s.src, s.edits = src, []

    def run(s):
        for n in Parser(s.src).block():
            s.visit(n, False)
        return s.out(0, len(s.src))

    def out(s, a, b):
        """source a..b with the edits inside it applied"""
        r, i = [], a
        for x, y, t in sorted(s.edits):
            if x >= a and y <= b:
                r.append(s.src[i:x]); r.append(t); i = y
        r.append(s.src[i:b])
        return "".join(r)

    def put(s, a, b, t):
        s.edits = [e for e in s.edits if not (e[0] >= a and e[1] <= b)]
        s.edits.append((a, b, t))

    def visit(s, n, strong, plain=True):
        k = n.kind
        if k == "str":
            if plain and texty(value(n.v), strong):
                s.put(n.a, n.b, f"tr({quote(value(n.v)) if n.v[0] == '[' else n.v})")
        elif k == "bin":
            if n.op == "..":
                s.concat(n, strong, plain)
            elif n.op in ("==", "~=", "<", ">", "<=", ">="):
                s.visit(n.l, False, n.l.kind != "str"); s.visit(n.r, False, n.r.kind != "str")
            elif n.op == "and":
                s.visit(n.l, False, plain); s.visit(n.r, strong, plain)
            else:
                s.visit(n.l, strong, plain); s.visit(n.r, strong, plain)
        elif k == "un":
            s.visit(n.e, False, plain)
        elif k == "paren":
            s.visit(n.e, strong, plain)
        elif k == "func":
            for x in n.body:
                s.visit(x, False)
        elif k == "table":
            for key, kx, v in n.f:
                if kx:
                    s.visit(kx, False, False)
                if key in NOT_TEXT_KEY and v.kind in ("str", "bin"):
                    s.visit(v, False, False)
                else:
                    s.visit(v, key in TEXT_KEY)
        elif k == "dot":
            s.visit(n.e, False, False)
        elif k == "index":
            s.visit(n.e, False, False); s.visit(n.key, False, False)
        elif k == "call":
            name = fn_name(s.src, n.e)
            if name == "string.format" and n.args and n.args[0].kind == "str" and plain and texty(value(n.args[0].v).replace("%d", "").replace("%s", ""), strong) \
                    and re.search(r"[A-Za-z]{2,}", re.sub(r"%[-+#0-9.]*[a-zA-Z]", "", value(n.args[0].v))):
                for a in n.args[1:]:
                    s.visit(a, True)
                inner = s.out(n.args[0].a, n.b)
                s.put(n.a, n.b, "trf(" + inner)
                return
            ok = not NOT_TEXT_FN.match(name)
            if n.e.kind == "dot" and getattr(n.e, "method", False) and n.e.f in NOT_TEXT_METHOD:
                ok = False
                s.visit(n.e.e, strong, plain)
            elif n.e.kind == "dot":
                s.visit(n.e.e, strong, plain and n.e.e.kind != "str" or (n.e.f == "format" and plain))
            else:
                s.visit(n.e, False, False)
            strongf = name in ("ui.toast", "ui.set_topbar_title") or name.endswith(":set_text") or re.match(r"^(S|gx\.screen)\.text", name)
            for a in n.args:
                s.visit(a, strongf, ok or a.kind not in ("str", "bin"))

    def concat(s, n, strong, plain):
        ops = []

        def flat(x):
            if x.kind == "bin" and x.op == "..":
                flat(x.l); flat(x.r)
            else:
                ops.append(x)
        flat(n)
        # n .. (n == 1 and " book" or " books")  ->  trn("%s book", "%s books", n)
        parts, i = [], 0
        while i < len(ops):
            o = ops[i]
            if plain and i + 1 < len(ops) and o.kind != "str":
                q = ops[i + 1]
                e = q.e if q.kind == "paren" else q
                src_o = re.sub(r"\s", "", s.src[o.a:o.b])
                if e.kind == "bin" and e.op == "or" and e.r.kind == "str" and e.l.kind == "bin" and e.l.op == "and" and e.l.r.kind == "str" \
                        and e.l.l.kind == "bin" and e.l.l.op == "==" and s.src[e.l.l.r.a:e.l.l.r.b] == "1" \
                        and re.sub(r"\s", "", s.src[e.l.l.l.a:e.l.l.l.b]) == src_o:
                    s.visit(o, False)
                    one, many = value(e.l.r.v).replace("%", "%%"), value(e.r.v).replace("%", "%%")
                    tail = ""
                    if one != many and not one and many.strip() == "s" and i + 2 < len(ops):
                        pass
                    parts.append(("expr", f"trn({quote('%s' + one)}, {quote('%s' + many)}, {s.out(o.a, o.b)})", q.b))
                    i += 2
                    continue
            if o.kind == "str":
                parts.append(("lit", value(o.v), o))
            else:
                s.visit(o, False, plain)
                parts.append(("expr", s.out(o.a, o.b), o.b))
            i += 1
        lit = "".join(p[1] for p in parts if p[0] == "lit")
        want = plain and any(p[0] == "lit" and re.search(r"[A-Za-z]{2,}", p[1]) for p in parts) and \
            (texty(lit, strong) or any(texty(p[1], strong) for p in parts if p[0] == "lit") or
             (strong and re.search(r"[A-Za-z]", lit)))
        if want and re.search(r"^\s*(/|https?:)", lit):
            want = False
        if want:
            # a chain of literals only is one text
            if all(p[0] == "lit" for p in parts):
                s.put(n.a, n.b, f"tr({quote(lit)})")
                return
            tpl = "".join(p[1].replace("%", "%%") if p[0] == "lit" else "%s" for p in parts)
            args = [p[1] for p in parts if p[0] == "expr"]
            s.put(n.a, n.b, f"trf({quote(tpl)}, {', '.join(args)})")
        elif any(p[0] == "expr" and p[1].startswith("trn(") for p in parts):
            s.put(n.a, n.b, " .. ".join(p[1] if p[0] == "expr" else s.src[p[2].a:p[2].b] for p in parts))


# ---------------------------------------------------------------- collect

def lua_texts(path):
    src = path.read_text()
    toks = lex(src)
    out = []
    for i, t in enumerate(toks):
        if t.k == "name" and t.v in ("tr", "trf", "trn") and i + 2 < len(toks) and toks[i + 1].v == "(" and toks[i + 2].k in ("str", "long"):
            # "a" .. "b" inside the call counts as one text
            def lit(j):
                v = value(toks[j].v); j += 1
                while toks[j].v == ".." and toks[j + 1].k in ("str", "long"):
                    v += value(toks[j + 1].v); j += 2
                return v, j
            one, j = lit(i + 2)
            many = None
            if t.v == "trn" and toks[j].v == "," and toks[j + 1].k in ("str", "long"):
                many, j = lit(j + 1)
            out.append((one, many, src.count("\n", 0, t.a) + 1))
    return out


CSTR = r'"(?:\\.|[^"\\])*"(?:\s*"(?:\\.|[^"\\])*")*'


def cvalue(s):
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', s)
    t = "".join(parts)
    raw = re.sub(r"\\x([0-9a-fA-F]{2})", lambda m: chr(int(m.group(1), 16)), t)
    if raw != t:
        raw = raw.encode("latin-1", "ignore").decode("utf-8", "ignore")
    return raw.replace("\\n", "\n").replace('\\"', '"').replace("\\t", "\t").replace("\\\\", "\\")


def c_texts(path):
    src = path.read_text()
    out = []

    def add(m, g=1):
        v = cvalue(m.group(g))
        if re.search(r"[A-Za-z]{2}", v):
            out.append((v, None, src.count("\n", 0, m.start()) + 1))
    for m in re.finditer(r"\b(?:T|N_|i18n_tr)\(\s*(" + CSTR + r")\s*\)", src):
        add(m)
    if path.name == "settings.c":
        for m in re.finditer(r"\.(?:label|help|section)\s*=\s*(" + CSTR + ")", src):
            add(m)
        for block in re.finditer(r"setting_option o_\w+\[\] = \{(.*?)\{ 0, 0 \}", src, re.S):
            for m in re.finditer(r'\{\s*"[^"]*",\s*(' + CSTR + r')(?:,\s*(?:NULL|' + CSTR + r'),\s*(' + CSTR + r'))?\s*\}', block.group(1)):
                for g in (1, 2):
                    if m.group(g) and re.search(r"[A-Za-z]{2}", cvalue(m.group(g))):
                        out.append((cvalue(m.group(g)), None, src.count("\n", 0, block.start(1) + m.start()) + 1))
        cats = re.search(r"setting_category categories\[\] = \{(.*?)\n\};", src, re.S)
        for m in re.finditer(r'\{\s*"\w+",\s*(' + CSTR + r'),\s*"\w+",\s*(' + CSTR + ")", cats.group(1)):
            for g in (1, 2):
                if cvalue(m.group(g)):
                    out.append((cvalue(m.group(g)), None, 0))
    if path.name == "timezone.c":
        pass
    return out


def ini_texts(path):
    out = []
    for n, l in enumerate(path.read_text().split("\n"), 1):
        m = re.match(r"(label|help|section|options)\s*=\s*(.+)$", l.strip())
        if not m:
            continue
        # options = value=Label | value=Label: the system translates each label
        for v in ([o.split("=", 1)[-1] for o in m.group(2).split("|")] if m.group(1) == "options" else [m.group(2)]):
            if re.search(r"[A-Za-z]{2}", v):
                out.append((v.strip(), None, n))
    return out


def sources(d):
    """(files, locale folder, name) of a package folder, or of the system"""
    if d is None:
        files = sorted((REPO / "rootfs/usr/lib/glyphex/lua").glob("*.lua")) + sorted((REPO / "packages").glob("*/*.lua"))
        files += sorted((REPO / "userspace").rglob("*.c")) + sorted((REPO / "packages").glob("*/settings.ini"))
        return files, REPO / "rootfs/usr/share/glyphex/locale", "GlyphexOS"
    return sorted(p for p in d.rglob("*.lua")) + sorted(d.glob("settings.ini")), d / "locale", d.name


def collect(d):
    files, loc, name = sources(d)
    base = REPO if d is None else d
    texts = {}
    for f in files:
        got = lua_texts(f) if f.suffix == ".lua" else c_texts(f) if f.suffix == ".c" else ini_texts(f)
        for one, many, line in got:
            if not one.strip():
                continue
            e = texts.setdefault(one, {"many": None, "ref": []})
            if many:
                e["many"] = many
            e["ref"].append(f"{f.relative_to(base)}:{line}" if line else str(f.relative_to(base)))
    # texts that reach tr() through a variable: names from data files, from C, ...
    extra = loc / "extra.txt"
    for t in extra.read_text().split("\n") if extra.exists() else []:
        if t.strip() and not t.startswith("#"):
            texts.setdefault(t, {"many": None, "ref": []})["ref"].append("locale/extra.txt")
    return texts, loc, name


def po_quote(s):
    if "\n" in s[:-1]:
        return '""\n' + "\n".join(quote(l) for l in re.findall(r"[^\n]*\n|[^\n]+$", s))
    return quote(s)


PLURALS = {"ar": 6, "cs": 3, "pl": 3, "ru": 3, "uk": 3, "ja": 1, "ko": 1, "zh": 1, "vi": 1, "th": 1, "id": 1}
RULE = {1: "nplurals=1; plural=0;", 2: "nplurals=2; plural=(n != 1);"}


def read_po(path):
    out, cur, field = {}, None, None
    if not path.exists():
        return out
    for line in path.read_text().splitlines():
        line = line.strip()
        m = re.match(r'(msgid_plural|msgid|msgstr(?:\[(\d)\])?)\s+(".*")$', line)
        if m:
            f = m.group(1)
            if f == "msgid":
                cur = {"id": "", "str": {}}
                field = ("id", None)
                cur["id"] = value(m.group(3))
                out[id(cur)] = cur
            elif f == "msgid_plural":
                field = ("many", None); cur["many"] = value(m.group(3))
            else:
                k = int(m.group(2) or 0); field = ("str", k); cur["str"][k] = value(m.group(3))
        elif line.startswith('"') and cur is not None:
            if field[0] == "str":
                cur["str"][field[1]] += value(line)
            else:
                cur[field[0]] += value(line)
    return {c["id"]: [c["str"][k] for k in sorted(c["str"])] for c in out.values() if c["id"]}


def write_po(path, texts, tr, lang, name):
    n = PLURALS.get(lang, 2)
    o = [f'# {name}: {lang or "template"}', 'msgid ""', 'msgstr ""', '"Content-Type: text/plain; charset=UTF-8\\n"']
    if lang:
        o.append(f'"Language: {lang}\\n"')
        o.append(f'"Plural-Forms: {RULE.get(n, f"nplurals={n}; plural=0;")}\\n"')
    for one in sorted(texts, key=lambda k: (texts[k]["ref"][0].split(":")[0], int((texts[k]["ref"][0].split(":") + ["0"])[1] or 0))):
        e = texts[one]
        if not lang:
            o.append("")
            o.append("#: " + " ".join(e["ref"][:4]))
        else:
            o.append("")
        if "%" in one:
            o.append("#, c-format") if not lang else None
        o.append("msgid " + po_quote(one))
        t = tr.get(one, [])
        if e["many"]:
            o.append("msgid_plural " + po_quote(e["many"]))
            for i in range(n):
                o.append(f"msgstr[{i}] " + po_quote(t[i] if i < len(t) else ""))
        else:
            o.append("msgstr " + po_quote(t[0] if t else ""))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(o) + "\n")


def check(one, t):
    """the same % fields, or why not"""
    want = sorted(re.findall(r"%(?:\d+\$)?[-+#0-9.]*([a-zA-Z])", one.replace("%%", "")))
    for s in t:
        if s and sorted(re.findall(r"%(?:\d+\$)?[-+#0-9.]*([a-zA-Z])", s.replace("%%", ""))) != want:
            return f"fields differ: {one!r} -> {s!r}"
    return None


def main():
    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help"):
        print(__doc__); return
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == "mark":
        for f in args:
            p = Path(f); src = p.read_text(); new = Marker(src).run()
            Parser(new).block()
            if new != src:
                p.write_text(new)
                print(f, new.count("tr("), new.count("trf("), new.count("trn("))
        return
    lang = None
    if cmd in ("todo", "fill"):
        lang = args.pop(0)
    data = args.pop(0) if cmd == "fill" else None
    dirs = [Path(a) for a in args] or [None]
    fill = {}
    if data:
        for line in Path(data).read_text().splitlines():
            if "\t" in line:
                a, b = line.split("\t", 1)
                fill[a.replace("\\n", "\n")] = [x.replace("\\n", "\n") for x in (b.split(" | ") if " | " in b else [b])]
    gaps = 0
    for d in dirs:
        texts, loc, name = collect(d)
        pos = sorted(loc.glob("*.po"))
        if cmd in ("template", "update"):
            write_po(loc / "template.pot", texts, {}, None, name)
            print(f"{name}: {len(texts)} texts")
        if cmd == "update":
            for p in pos:
                write_po(p, texts, read_po(p), p.stem, name)
        elif cmd == "todo":
            have = read_po(loc / f"{lang}.po")
            for one in texts:
                if not any(have.get(one, [])):
                    print((one + (" ||| " + texts[one]["many"] if texts[one]["many"] else "")).replace("\n", "\\n"))
        elif cmd == "fill":
            p = loc / f"{lang}.po"
            have = read_po(p)
            n = 0
            for one in texts:
                if one in fill:
                    bad = check(one, fill[one])
                    if bad and not texts[one]["many"]:
                        print("skipped,", bad); continue
                    have[one] = fill[one]; n += 1
            write_po(p, texts, have, lang, name)
            print(f"{name} {lang}: {n} added, {sum(1 for t in texts if any(have.get(t, [])))} of {len(texts)}")
        elif cmd == "stats":
            for p in pos:
                have = read_po(p)
                print(f"{name:16} {p.stem:4} {sum(1 for t in texts if any(have.get(t, []))):5} of {len(texts)}")
        elif cmd == "missing":
            for p in pos:
                have = read_po(p)
                for t in texts:
                    if not any(have.get(t, [])):
                        print(f"{name} {p.stem}: {t!r}"); gaps += 1
    if gaps:
        sys.exit(f"{gaps} translations are missing")


main()
