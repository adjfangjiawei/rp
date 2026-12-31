#!/usr/bin/env python3
"""Automatic giant-object / flat-function check for the rp C++ sources.

Scans C++ translation units under Source/ and reports:
  * oversized files (line count over threshold)
  * oversized functions/lambdas (declaration start to closing brace)
  * "flat" functions: long bodies with many statements at the function's
    base brace depth (long straight-line runs that should be factored
    into named helpers/phases instead of staying inline)

The scanner is intentionally dependency-free: it strips comments and
string/char literals, then walks brace depth with a small heuristic
function/lambda detector. It is a maintenance alarm, not a parser.

Examples:
  python3 tools/check_giants.py
  python3 tools/check_giants.py --max-file-lines 1500 --max-function-lines 300
  python3 tools/check_giants.py --json > giants.json
Exit code is non-zero when any hard threshold (--fail-*) is exceeded.
"""
from __future__ import annotations

import argparse
import bisect
import json
import re
import sys
from pathlib import Path

TOKEN_RE = re.compile(r"[A-Za-z_]\w*|::|->|\+\+|--|==|!=|<=|>=|&&|\|\||<<|>>|\S")
CONTROL_KEYWORDS = {"if", "for", "while", "switch", "catch"}
BRANCH_KEYWORDS = CONTROL_KEYWORDS


def clean_code(text: str) -> str:
    """Blank out comments and literals while preserving line layout."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        # Raw string: R"delim( ... )delim"
        if c == "R" and i + 1 < n and text[i + 1] == '"':
            j = i + 2
            delim = ""
            while j < n and text[j] != "(" and j - i < 20:
                delim += text[j]
                j += 1
            if j < n and text[j] == "(":
                end = ")" + delim + '"'
                k = text.find(end, j)
                stop = n if k < 0 else k + len(end)
                out.append("".join("\n" if ch == "\n" else " " for ch in text[i:stop]))
                i = stop
                continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("".join("\n" if ch == "\n" else " " for ch in text[i:j]))
            i = j
            continue
        if c == '"' or c == "'":
            quote = c
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == quote:
                    j += 1
                    break
                if text[j] == "\n":
                    break
                j += 1
            out.append("".join("\n" if ch == "\n" else " " for ch in text[i:j]))
            i = j
            continue
        out.append(c)
        i += 1
    return "".join(out)


def tokenize(cleaned: str):
    line_starts = [0]
    for m in re.finditer("\n", cleaned):
        line_starts.append(m.end())
    toks = []  # (token, line)
    for m in TOKEN_RE.finditer(cleaned):
        line = bisect.bisect_right(line_starts, m.start())
        toks.append((m.group(0), line))
    return toks


def scan_functions(path: Path, root: Path):
    text = path.read_text(encoding="utf-8", errors="replace")
    cleaned = clean_code(text)
    toks = tokenize(cleaned)

    depth_before = []
    depth = 0
    for tok, _line in toks:
        depth_before.append(depth)
        if tok == "{":
            depth += 1
        elif tok == "}":
            depth = max(0, depth - 1)

    def decl_start(idx: int) -> int:
        dep = depth_before[idx]
        j = idx - 1
        while j >= 0 and idx - j <= 800:
            tt = toks[j][0]
            if (tt == ";" and depth_before[j] == dep) or (
                tt == "{" and depth_before[j] == dep - 1
            ) or (tt == "}" and depth_before[j] == dep + 1):
                return j + 1
            j -= 1
        return max(0, idx - 300)

    def matching_open_paren(close_idx: int) -> int:
        d = 0
        j = close_idx
        while j >= 0:
            t = toks[j][0]
            if t == ")":
                d += 1
            elif t == "(":
                d -= 1
                if d == 0:
                    return j
            j -= 1
        return -1

    def qualified_name_before(paren_idx: int):
        if paren_idx <= 0:
            return None
        prev = toks[paren_idx - 1][0]
        if not re.fullmatch(r"[A-Za-z_]\w*", prev) or prev in CONTROL_KEYWORDS:
            return None
        name = prev
        q = paren_idx - 1
        while (
            q >= 2
            and toks[q - 1][0] == "::"
            and re.fullmatch(r"[A-Za-z_]\w*", toks[q - 2][0])
        ):
            name = toks[q - 2][0] + "::" + name
            q -= 2
        if q >= 1 and toks[q - 1][0] == "~":
            name = "~" + name
        return name

    def function_name(start: int, brace_idx: int):
        """First top-level '(' in the declaration segment gives the name."""
        paren_depth = 0
        for k in range(start, brace_idx):
            t = toks[k][0]
            if t == "(":
                if paren_depth == 0:
                    name = qualified_name_before(k)
                    if name:
                        return name
                paren_depth += 1
            elif t == ")":
                paren_depth = max(0, paren_depth - 1)
        return None

    def lambda_name(brace_idx: int):
        open_paren = matching_open_paren(brace_idx - 1)
        if open_paren <= 0 or toks[open_paren - 1][0] != "]":
            return None
        # Walk back over the capture brackets to find `name = [` if present.
        bracket_depth = 0
        j = open_paren - 1
        while j >= 0:
            t = toks[j][0]
            if t == "]":
                bracket_depth += 1
            elif t == "[":
                bracket_depth -= 1
                if bracket_depth == 0:
                    if j >= 2 and toks[j - 1][0] == "=" and re.fullmatch(r"[A-Za-z_]\w*", toks[j - 2][0]):
                        return toks[j - 2][0] + " (lambda)"
                    return "<lambda>"
            j -= 1
        return "<lambda>"

    funcs = []
    stack = []
    cur_depth = 0
    for idx, (tok, line) in enumerate(toks):
        if tok == "{":
            is_func = False
            name = None
            start_line = line
            if idx > 0 and toks[idx - 1][0] == ")":
                open_paren = matching_open_paren(idx - 1)
                if open_paren > 0 and toks[open_paren - 1][0] == "]":
                    lname = lambda_name(idx)
                    if lname:
                        is_func = True
                        name = lname
                        # Start at the capture '[' when we can find it nearby.
                        j = open_paren - 1
                        d = 0
                        start_line = toks[open_paren - 1][1]
                        while j >= 0:
                            if toks[j][0] == "]":
                                d += 1
                            elif toks[j][0] == "[":
                                d -= 1
                                if d == 0:
                                    start_line = toks[j][1]
                                    if j >= 2 and toks[j - 1][0] == "=":
                                        start_line = toks[j - 2][1]
                                    break
                            j -= 1
                else:
                    s = decl_start(idx)
                    nm = function_name(s, idx)
                    if nm:
                        segment_head = " ".join(t for t, _ in toks[s:idx]).split("(", 1)[0]
                        if "=" not in segment_head:
                            is_func = True
                            name = nm
                            start_line = toks[s][1] if s < idx else line
            stack.append(
                {
                    "func": is_func,
                    "name": name,
                    "start": start_line,
                    "depth": cur_depth,
                    "max_rel": 0,
                    "base_stmts": 0,
                    "branches": 0,
                }
            )
            cur_depth += 1
            continue
        if tok == "}":
            if stack:
                fr = stack.pop()
                cur_depth = max(0, cur_depth - 1)
                if fr["func"]:
                    funcs.append(
                        {
                            "file": str(path.relative_to(root)),
                            "line": fr["start"],
                            "name": fr["name"],
                            "lines": line - fr["start"] + 1,
                            "max_depth": fr["max_rel"],
                            "base_stmts": fr["base_stmts"],
                            "branches": fr["branches"],
                        }
                    )
            continue
        for fr in stack:
            if not fr["func"]:
                continue
            rel = cur_depth - fr["depth"]
            if rel > fr["max_rel"]:
                fr["max_rel"] = rel
            if cur_depth == fr["depth"] + 1 and tok == ";":
                fr["base_stmts"] += 1
            if tok in BRANCH_KEYWORDS:
                fr["branches"] += 1
    return funcs


def is_flat(fn, min_lines: int, min_base_stmts: int) -> bool:
    return fn["lines"] >= min_lines and fn["base_stmts"] >= min_base_stmts


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    here = Path(__file__).resolve()
    default_root = here.parents[1] if len(here.parents) > 1 else Path.cwd()
    ap.add_argument("--root", type=Path, default=default_root, help="repo root (default: parent of tools/)")
    ap.add_argument("--max-file-lines", type=int, default=1200, help="report files longer than this")
    ap.add_argument("--max-function-lines", type=int, default=250, help="report functions longer than this")
    ap.add_argument("--flat-min-lines", type=int, default=120, help="flat-function minimum length")
    ap.add_argument("--flat-min-base-stmts", type=int, default=25, help="flat-function minimum base-depth statements")
    ap.add_argument("--top", type=int, default=40, help="how many largest functions to list in text mode")
    ap.add_argument("--fail-file-lines", type=int, default=0, help="exit non-zero above this file size (0 = use --max-file-lines)")
    ap.add_argument("--fail-function-lines", type=int, default=0, help="exit non-zero above this function size (0 = use --max-function-lines)")
    ap.add_argument("--json", action="store_true", help="emit JSON")
    args = ap.parse_args(argv)

    root = args.root.resolve()
    files = sorted(
        list(root.glob("Source/**/*.cpp")) + list(root.glob("Source/**/*.h"))
    )
    file_stats = []
    funcs = []
    for path in files:
        text = path.read_text(encoding="utf-8", errors="replace")
        file_stats.append(
            {"file": str(path.relative_to(root)), "lines": text.count("\n") + (0 if text.endswith("\n") or not text else 1)}
        )
        funcs.extend(scan_functions(path, root))

    file_stats.sort(key=lambda d: d["lines"], reverse=True)
    funcs.sort(key=lambda d: d["lines"], reverse=True)
    flat = [f for f in funcs if is_flat(f, args.flat_min_lines, args.flat_min_base_stmts)]
    flat.sort(key=lambda d: (d["base_stmts"], d["lines"]), reverse=True)

    fail_file = args.fail_file_lines or args.max_file_lines
    fail_func = args.fail_function_lines or args.max_function_lines
    bad_files = [f for f in file_stats if f["lines"] > fail_file]
    bad_funcs = [f for f in funcs if f["lines"] > fail_func]

    if args.json:
        print(json.dumps(
            {
                "files": file_stats,
                "functions": funcs,
                "flat": flat,
                "thresholds": {
                    "max_file_lines": args.max_file_lines,
                    "max_function_lines": args.max_function_lines,
                    "flat_min_lines": args.flat_min_lines,
                    "flat_min_base_stmts": args.flat_min_base_stmts,
                },
            },
            ensure_ascii=False,
            indent=2,
        ))
    else:
        print(f"scanned {len(files)} files, {len(funcs)} functions/lambdas under {root}")
        print(f"\n== largest files (>{args.max_file_lines} lines flagged) ==")
        for f in file_stats[:15]:
            mark = "  <-- GIANT" if f["lines"] > args.max_file_lines else ""
            print(f"{f['lines']:5d}  {f['file']}{mark}")
        print(f"\n== largest functions (>{args.max_function_lines} lines flagged) ==")
        for fn in funcs[: args.top]:
            mark = "  <-- GIANT" if fn["lines"] > args.max_function_lines else ""
            print(
                f"{fn['lines']:4d}  {fn['file']}:{fn['line']}  {fn['name']}  "
                f"depth={fn['max_depth']} baseStmts={fn['base_stmts']} branches={fn['branches']}{mark}"
            )
        print(f"\n== flat functions (>={args.flat_min_lines} lines, >={args.flat_min_base_stmts} base stmts) ==")
        if not flat:
            print("  (none)")
        for fn in flat[: args.top]:
            print(
                f"{fn['lines']:4d}  {fn['file']}:{fn['line']}  {fn['name']}  "
                f"depth={fn['max_depth']} baseStmts={fn['base_stmts']} branches={fn['branches']}"
            )
        print(
            f"\nsummary: files>{fail_file}: {len(bad_files)}, "
            f"functions>{fail_func}: {len(bad_funcs)}, flat: {len(flat)}"
        )
    return 1 if (bad_files or bad_funcs) else 0


if __name__ == "__main__":
    sys.exit(main())
