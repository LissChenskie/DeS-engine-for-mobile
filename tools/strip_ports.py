#!/usr/bin/env python3
"""Takes the Windows and macOS branches out of C/C++ sources: python tools/strip_ports.py <file or folder> ...

_WIN32, _WIN64, __APPLE__, _MSC_VER, __MINGW32__ and TARGET_OS_* count as never defined; every #if that this alone decides is
resolved, one that depends on anything else stays as it is. Nothing the Android compiler sees changes."""
import os, re, sys

OFF = {"_WIN32", "_WIN64", "__APPLE__", "_MSC_VER", "__MINGW32__", "__OBJC__", "TARGET_OS_OSX", "TARGET_OS_MAC"}
TOK = re.compile(r"\s*(&&|\|\||!(?!=)|\(|\)|[A-Za-z_]\w*|\S)")


def evaluate(expr):
    """True, False or None (cannot say) of an #if expression."""
    expr = re.sub(r"/\*.*?\*/|//.*", " ", expr)
    toks, pos = [], 0
    expr = expr.strip()
    while pos < len(expr):
        m = TOK.match(expr, pos)
        if not m:
            return None
        toks.append(m.group(1)); pos = m.end()
    i = 0

    def peek():
        return toks[i] if i < len(toks) else None

    def atom():
        nonlocal i
        t = peek()
        if t is None:
            raise ValueError
        i += 1
        if t == "!":
            v = atom()
            return None if v is None else not v
        if t == "(":
            v = either()
            if peek() != ")":
                raise ValueError
            i += 1
            return v
        if t == "defined":
            par = peek() == "("
            if par:
                i += 1
            name = peek(); i += 1
            if par:
                if peek() != ")":
                    raise ValueError
                i += 1
            return False if name in OFF else None
        if t in OFF:
            if peek() in (None, "&&", "||", ")"):
                return False
        if t in ("0", "1") and peek() in (None, "&&", "||", ")"):
            return None                     # an author's own switch: leave it
        # anything else: skip to the end of this operand
        depth = 0
        while peek() is not None:
            t = peek()
            if t == "(":
                depth += 1
            elif t == ")":
                if not depth:
                    break
                depth -= 1
            elif t in ("&&", "||") and not depth:
                break
            i += 1
        return None

    def both():
        nonlocal i
        v = atom()
        while peek() == "&&":
            i += 1
            w = atom()
            v = False if v is False or w is False else (None if v is None or w is None else True)
        return v

    def either():
        nonlocal i
        v = both()
        while peek() == "||":
            i += 1
            w = both()
            v = True if v is True or w is True else (None if v is None or w is None else False)
        return v

    try:
        v = either()
        return v if i == len(toks) else None
    except (ValueError, IndexError):
        return None


DIRECTIVE = re.compile(r"^\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)$", re.S)


def strip(text):
    lines = text.split("\n")
    out, stack, i, in_comment = [], [], 0, False
    # stack entry: kind ("plain" or "solved"), live before, whether a branch was taken, whether an #if was written
    live = True
    while i < len(lines):
        j = i
        while lines[j].rstrip("\r").endswith("\\") and j + 1 < len(lines):
            j += 1
        chunk = lines[i:j + 1]
        joined = " ".join(c.rstrip("\r").rstrip("\\") for c in chunk)
        m = None if in_comment else DIRECTIVE.match(joined)
        if not m:
            if live:
                out += chunk
            s = re.sub(r'"(\\.|[^"\\])*"', '""', joined)
            while True:                     # follow block comments: a directive inside one is text
                if in_comment:
                    k = s.find("*/")
                    if k < 0:
                        break
                    s = s[k + 2:]; in_comment = False
                else:
                    a, b = s.find("/*"), s.find("//")
                    if a < 0 or (0 <= b < a):
                        break
                    s = s[a + 2:]; in_comment = True
            i = j + 1
            continue
        word, rest = m.group(1), m.group(2)
        if word in ("if", "ifdef", "ifndef"):
            name = rest.split()[0] if rest.split() else ""
            v = evaluate(rest) if word == "if" else (None if name not in OFF else word == "ifndef")
            if v is None or not live:
                stack.append(["plain", live, None, True])
                if live:
                    out += chunk
            else:
                stack.append(["solved", live, v, False])
                live = v
        elif word == "elif":
            s = stack[-1]
            if s[0] == "plain":
                if s[1]:
                    v = evaluate(rest)
                    if v is False:
                        live = False        # this branch never happens
                    elif v is True:
                        raise ValueError("an #elif that is always true")
                    else:
                        live = True; out += chunk
            elif s[2]:
                live = False
            else:
                v = evaluate(rest)
                if v is None:               # the first branch nobody can decide becomes the #if
                    head = re.sub(r"#(\s*)elif", r"#\1if", chunk[0], count=1)
                    out += [head] + chunk[1:] if s[1] else []
                    s[0], s[2], s[3] = "plain", None, True
                    live = s[1]
                else:
                    s[2] = v
                    live = s[1] and v
        elif word == "else":
            s = stack[-1]
            if s[0] == "plain":
                live = s[1]
                if live:
                    out += chunk
            else:
                live = s[1] and not s[2]
                s[2] = True
        else:
            s = stack.pop()
            live = s[1]
            if s[0] == "plain" and live:
                out += chunk
        i = j + 1
    if stack:
        raise ValueError("unbalanced #if")
    return "\n".join(out)


def main():
    files = []
    for a in sys.argv[1:]:
        if os.path.isdir(a):
            for d, _, names in os.walk(a):
                files += [os.path.join(d, n) for n in names if n.endswith((".c", ".cpp", ".h", ".hpp", ".inc"))]
        else:
            files.append(a)
    gone = 0
    for f in files:
        with open(f, encoding="utf-8", errors="surrogateescape", newline="") as h:
            s = h.read()
        if not any(n in s for n in OFF):
            continue
        try:
            t = strip(s)
        except (ValueError, IndexError) as e:
            print("left as it is: %s (%s)" % (f, e)); continue
        if t != s:
            n = s.count("\n") - t.count("\n")
            gone += n
            print("%6d  %s" % (n, f))
            with open(f, "w", encoding="utf-8", errors="surrogateescape", newline="") as h:
                h.write(t)
    print("%d lines out" % gone)


if __name__ == "__main__":
    main()
