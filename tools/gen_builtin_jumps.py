#!/usr/bin/env python3
"""Add direct jumps into the built-in dispatch groups of src/game.cpp.

Each dispatch_builtins_N lambda is a long chain of `if (name == "...")`
statements. call() already learns which group handles a function; this script
lets it also skip the statements in front of the handler. For every name it
finds the first top-level statement that mentions that name (or the first
statement that could run for any name, whichever comes first), puts a label
there and emits a table that call() uses to jump straight to it.

A statement is skipped only when its condition requires name to equal one of
its literals, so skipping it cannot change what happens for another name.
Lambda declarations are skipped through a chain of switches, because a goto
may not jump over them.

Generated lines end in "// gen-jump"; running the script again removes them
first, so re-run it after editing the dispatch groups:
    python3 tools/gen_builtin_jumps.py src/game.cpp
"""
import re
import sys

MARK = ' // gen-jump'
TABLE_BEGIN = '    // BEGIN GENERATED BUILTIN JUMPS (tools/gen_builtin_jumps.py)'
TABLE_END = '    // END GENERATED BUILTIN JUMPS'
NAME = r'(?<![.>_"\w])name\b'


def strip_strings(text):
    return re.sub(r'"(?:[^"\\]|\\.)*"', '""', text)


def groups(src):
    for i, line in enumerate(src):
        m = re.match(r'^        auto dispatch_builtins_(\d+) = \[&\]\(\) REGML_NOINLINE_LAMBDA -> std::optional<Value> \{$',
                     line)
        if m:
            j = i + 1
            while src[j] != '        };':
                j += 1
            yield int(m.group(1)), i, j


def statements(src, begin, end):
    out = []
    pp = 0
    cur = None
    for i in range(begin + 1, end):
        line = src[i]
        if line.startswith('#'):
            if re.match(r'#\s*if', line):
                pp += 1
            elif re.match(r'#\s*endif', line):
                pp -= 1
            if cur:
                cur['lines'].append(i)
                cur['has_pp'] = True
            continue
        if re.match(r'^ {12}\S', line) and not line.strip().startswith(('}', 'else', '//')):
            cur = {'start': i, 'lines': [i], 'pp': pp, 'has_pp': False}
            out.append(cur)
        elif cur:
            cur['lines'].append(i)
    for s in out:
        s['text'] = '\n'.join(src[i] for i in s['lines'])
        s['end'] = s['lines'][-1]
        # trailing blank, comment and preprocessor lines belong in front of the next statement
        while s['end'] > s['start'] and (not src[s['end']].strip() or src[s['end']].lstrip().startswith(('//', '#'))):
            s['end'] -= 1
    return out


def condition_of(text):
    t = strip_strings(text.lstrip())
    if not t.startswith('if ('):
        return None
    depth = 0
    for j in range(3, len(t)):
        if t[j] == '(':
            depth += 1
        elif t[j] == ')':
            depth -= 1
            if depth == 0:
                return t[3:j + 1]
    return None


def top_level_or_parts(cond):
    inner = cond[1:-1]
    parts, depth, last = [], 0, 0
    i = 0
    while i < len(inner):
        c = inner[i]
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
        elif depth == 0 and inner.startswith('||', i):
            parts.append(inner[last:i])
            last = i + 2
            i += 1
        i += 1
    parts.append(inner[last:])
    return parts


def name_guarded(text):
    """The statement does nothing unless name equals one of its literals."""
    cond = condition_of(text)
    if cond is None or ';' in cond:
        return False
    for m in re.finditer(NAME, cond):
        if not re.match(r'\s*==\s*""', cond[m.end():]):
            return False
    return all(re.search(NAME + r'\s*==', part) for part in top_level_or_parts(cond))


SCRIPT_LOOKUP = 'if (const auto it = heterogeneous_find(script_names, name); it != script_names.end())'


def classify(s):
    first = s['text'].lstrip()
    if s['pp'] == 0 and not s['has_pp'] and re.match(r'auto \w+ = \[[^\]]*\]\s*\(', first):
        return 'decl'
    # call_target() sends script names to execute() before call() ever runs, and
    # never labels the names this lookup could shadow, so the lookup is skippable.
    if first.startswith(SCRIPT_LOOKUP):
        return 'skip'
    # a top-level else would run for every other name
    if re.search(r'^ {12}(\} )?else\b', s['text'], re.M):
        return 'barrier'
    return 'skip' if name_guarded(s['text']) else 'barrier'


def generate(src):
    src = [line for line in src if not line.endswith(MARK)]
    if TABLE_BEGIN in src:
        b = src.index(TABLE_BEGIN)
        e = src.index(TABLE_END)
        del src[b:e + 1]
    inserts = {}  # line index -> list of lines to insert before it
    table = []
    for group, begin, end in list(groups(src)):
        ss = statements(src, begin, end)
        kinds = [classify(s) for s in ss]
        first_barrier = next((k for k, kind in enumerate(kinds) if kind == 'barrier'), len(ss))
        first_seen = {}
        for k, s in enumerate(ss):
            for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', s['text']):
                first_seen.setdefault(lit, k)
        targets = {}
        for lit, k in first_seen.items():
            if not re.fullmatch(r'[@A-Za-z_][@A-Za-z0-9_]*', lit):
                continue
            t = min(k, first_barrier)
            while t > 0 and ss[t]['pp'] != 0:
                t -= 1
            if t > 0:
                targets[lit] = t
        if not targets:
            continue
        decls = [k for k in range(first_barrier) if kinds[k] == 'decl']
        segments = [0] + decls  # segment j starts after decls[j-1]
        labels = set(targets.values()) | {d for d in decls if any(t > d for t in targets.values())}

        def switch_for(j):
            lo = decls[j - 1] if j > 0 else 0
            hi = decls[j] if j < len(decls) else len(ss)
            cases = [(t, t if t <= hi else hi) for t in sorted(set(targets.values())) if t > lo]
            if not cases:
                return None
            body = ' '.join(f'case {t}: goto jump_{d};' for t, d in cases)
            return f'            switch (jump) {{ {body} default: break; }}{MARK}'

        head = [f'            const std::uint16_t jump = std::exchange(pending_builtin_label, std::uint16_t{{0}});{MARK}']
        first_switch = switch_for(0)
        head.append(first_switch)
        inserts.setdefault(begin + 1, []).extend(head)
        for j, d in enumerate(decls):
            sw = switch_for(j + 1)
            if sw:
                inserts.setdefault(ss[d]['end'] + 1, []).append(sw)
        for t in sorted(labels):
            inserts.setdefault(ss[t]['start'], []).append(f'            jump_{t}:{MARK}')
        for lit, t in targets.items():
            table.append((lit, group, t))
    out = []
    for i, line in enumerate(src):
        out.extend(inserts.get(i, []))
        out.append(line)
    # the table goes right before the CallTarget struct
    anchor = next(i for i, line in enumerate(out) if line.startswith('    struct CallTarget {'))
    table.sort()
    rows = [TABLE_BEGIN,
            '    struct BuiltinJump {',
            '        std::string_view name;',
            '        std::uint8_t group;',
            '        std::uint16_t label;',
            '    };',
            '    static constexpr BuiltinJump builtin_jumps[] = {']
    rows += [f'        {{"{lit}", {g}, {t}}},' for lit, g, t in table]
    rows += ['    };', TABLE_END]
    out[anchor:anchor] = rows
    return out


def main():
    path = sys.argv[1]
    src = open(path).read().split('\n')
    out = generate(src)
    open(path, 'w').write('\n'.join(out))


if __name__ == '__main__':
    main()
