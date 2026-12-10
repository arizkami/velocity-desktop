#!/usr/bin/env python3
"""Finds the text SphereOS translates and checks it against the catalogues (src/sphere/i18n.h).

Text is what tr / trc / trf / trcf / trn / N_ / NC_ get as string literals in src/. For every
language in po/<lang>/*.po:

    tools/i18n/extract.py                 # what's untranslated, per file of the source
    tools/i18n/extract.py --add th FILE   # append the untranslated ones to po/th/FILE.po (empty msgstr)
    tools/i18n/extract.py --only src/shell/ ...   # just the messages used there
    tools/i18n/extract.py --unused        # catalogue entries nothing asks for any more
    tools/i18n/extract.py --pot OUT       # every message, as a .pot template

Exit status 1 if anything is untranslated (for CI with --strict).
"""
import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CALL = re.compile(r'(?<![\w.>:])(?:i18n::)?(tr|trc|trf|trcf|trn|N_|NC_)\s*\(')
ESC = {'n': '\n', 't': '\t', 'r': '\r', '\\': '\\', '"': '"', "'": "'", '0': '\0', 'a': '\a'}


def literal_run(src, i):
    """Adjacent C++ string literals at src[i:] (u8 / raw too): (text, end) or (None, i)."""
    out, found = [], False
    n = len(src)
    while True:
        while i < n and src[i] in ' \t\r\n':
            i += 1
        if src.startswith('u8"', i):
            i += 2
        if src.startswith('R"', i) or src.startswith('u8R"', i):
            j = src.index('"', i) + 1
            k = src.index('(', j)
            delim = ')' + src[j:k] + '"'
            e = src.index(delim, k)
            out.append(src[k + 1:e])
            i = e + len(delim)
            found = True
            continue
        if i < n and src[i] == '"':
            j = i + 1
            s = []
            while j < n and src[j] != '"':
                if src[j] == '\\':
                    c = src[j + 1]
                    if c in 'uU':
                        k = 4 if c == 'u' else 8
                        s.append(chr(int(src[j + 2:j + 2 + k], 16)))
                        j += 2 + k
                        continue
                    if c == 'x':
                        m = re.match(r'[0-9a-fA-F]+', src[j + 2:])
                        s.append(chr(int(m.group(0), 16)))
                        j += 2 + len(m.group(0))
                        continue
                    s.append(ESC.get(c, c))
                    j += 2
                else:
                    s.append(src[j])
                    j += 1
            out.append(''.join(s))
            i = j + 1
            found = True
            continue
        break
    return (''.join(out), i) if found else (None, i)


def skip_comma(src, i):
    while i < len(src) and src[i] in ' \t\r\n':
        i += 1
    return i + 1 if i < len(src) and src[i] == ',' else None


def strip_comments(src):
    """Blanks // and /* */ comments (keeping line numbers), leaving string literals alone."""
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if c == '"' or c == "'":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == '\\' else 1
            out.append(src[i:j + 1])
            i = j + 1
        elif src.startswith('R"', i) and (i == 0 or not (src[i - 1].isalnum() or src[i - 1] == '_')):
            k = src.index('(', i)
            delim = ')' + src[i + 2:k] + '"'
            e = src.index(delim, k) + len(delim)
            out.append(src[i:e])
            i = e
        elif src.startswith('//', i):
            j = src.find('\n', i)
            j = n if j < 0 else j
            i = j
        elif src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append('\n' * src.count('\n', i, j))
            i = j
        else:
            out.append(c)
            i += 1
    return ''.join(out)


def scan():
    """{(context, msgid): [file:line, ...]} in source order."""
    msgs = {}
    for base, dirs, files in os.walk(os.path.join(ROOT, 'src')):
        dirs.sort()
        for f in sorted(files):
            if not f.endswith(('.cpp', '.h')) or f == 'i18n.h':
                continue
            path = os.path.join(base, f)
            rel = os.path.relpath(path, ROOT)
            src = strip_comments(open(path, encoding='utf-8').read())
            for m in CALL.finditer(src):
                fn, i = m.group(1), m.end()
                line = src.count('\n', 0, m.start()) + 1
                ctx = ''
                if fn in ('trc', 'trcf', 'NC_'):
                    ctx, i = literal_run(src, i)
                    if ctx is None:
                        continue
                    i = skip_comma(src, i)
                    if i is None:
                        continue
                ids = []
                text, i = literal_run(src, i)
                if text is None:
                    continue
                ids.append(text)
                if fn == 'trn':
                    i = skip_comma(src, i)
                    if i is not None:
                        t2, i = literal_run(src, i)
                        if t2 is not None:
                            ids.append(t2)
                for t in ids:
                    if t:
                        msgs.setdefault((ctx, t), []).append(f'{rel}:{line}')
    return msgs


def po_unquote(s):
    s = s.strip()
    if not (s.startswith('"') and s.endswith('"')):
        return ''
    out, i, s = [], 0, s[1:-1]
    while i < len(s):
        if s[i] == '\\' and i + 1 < len(s):
            out.append(ESC.get(s[i + 1], s[i + 1]))
            i += 2
        else:
            out.append(s[i])
            i += 1
    return ''.join(out)


def read_po(path):
    """{(context, msgid): msgstr} of one .po file (fuzzy entries count as untranslated)."""
    entries, cur = {}, {}
    field, fuzzy = None, False

    def flush():
        nonlocal cur, field, fuzzy
        if 'msgid' in cur and cur['msgid']:
            entries[(cur.get('msgctxt', ''), cur['msgid'])] = '' if fuzzy else cur.get('msgstr', '')
        cur, field, fuzzy = {}, None, False

    for raw in open(path, encoding='utf-8'):
        line = raw.strip()
        if not line:
            flush()
        elif line.startswith('#,'):
            fuzzy = fuzzy or 'fuzzy' in line
        elif line.startswith('#'):
            continue
        elif line.startswith('msgctxt'):
            if cur.get('msgid'):
                flush()
            field = 'msgctxt'
            cur[field] = po_unquote(line[7:])
        elif line.startswith('msgid_plural'):
            field = None
        elif line.startswith('msgid'):
            if cur.get('msgid') and 'msgstr' in cur:
                flush()
            field = 'msgid'
            cur[field] = po_unquote(line[5:])
        elif line.startswith('msgstr['):
            if 'msgstr' not in cur:
                cur['msgstr'] = po_unquote(line[line.index(']') + 1:])
            field = None
        elif line.startswith('msgstr'):
            field = 'msgstr'
            cur[field] = po_unquote(line[6:])
        elif line.startswith('"') and field:
            cur[field] = cur.get(field, '') + po_unquote(line)
    flush()
    return entries


def catalogues():
    """{lang: {(ctx, id): msgstr}} over po/<lang>/*.po."""
    out = {}
    podir = os.path.join(ROOT, 'po')
    if not os.path.isdir(podir):
        return out
    for lang in sorted(os.listdir(podir)):
        d = os.path.join(podir, lang)
        if not os.path.isdir(d):
            continue
        cat = {}
        for f in sorted(os.listdir(d)):
            if f.endswith('.po'):
                for k, v in read_po(os.path.join(d, f)).items():
                    if v or k not in cat:
                        cat[k] = v
        out[lang] = cat
    return out


def po_quote(s):
    s = s.replace('\\', '\\\\').replace('"', '\\"').replace('\t', '\\t')
    if '\n' in s.rstrip('\n'):
        parts = s.split('\n')
        lines = [p + '\\n' for p in parts[:-1]] + ([parts[-1]] if parts[-1] else [])
        return '""\n' + '\n'.join(f'"{p}"' for p in lines)
    return '"' + s.replace('\n', '\\n') + '"'


def entry(ctx, msgid, msgstr, refs):
    out = ''.join(f'#: {r}\n' for r in refs[:3])
    if ctx:
        out += f'msgctxt {po_quote(ctx)}\n'
    out += f'msgid {po_quote(msgid)}\nmsgstr {po_quote(msgstr)}\n\n'
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--add', nargs=2, metavar=('LANG', 'FILE'), help='append untranslated messages to po/LANG/FILE.po')
    ap.add_argument('--unused', action='store_true', help='list catalogue entries no source uses')
    ap.add_argument('--pot', metavar='OUT', help='write every message to a .pot template')
    ap.add_argument('--only', action='append', metavar='PATH',
                    help='only messages used under this source path (repeatable), e.g. src/shell/')
    ap.add_argument('--strict', action='store_true', help='exit 1 when anything is untranslated')
    ap.add_argument('--quiet', '-q', action='store_true', help='counts only')
    a = ap.parse_args()

    msgs = scan()
    if a.only:
        msgs = {k: r for k, r in msgs.items() if any(x.startswith(p) for x in r for p in a.only)}
    cats = catalogues()
    if a.pot:
        with open(a.pot, 'w', encoding='utf-8') as f:
            f.write('msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\n')
            for (ctx, mid), refs in msgs.items():
                f.write(entry(ctx, mid, '', refs))
        print(f'{len(msgs)} messages -> {a.pot}')
        return 0
    if a.add:
        lang, name = a.add
        cat = cats.get(lang, {})
        missing = [(k, r) for k, r in msgs.items() if not cat.get(k) and k not in cat]
        path = os.path.join(ROOT, 'po', lang, name if name.endswith('.po') else name + '.po')
        os.makedirs(os.path.dirname(path), exist_ok=True)
        new = not os.path.exists(path)
        with open(path, 'a', encoding='utf-8') as f:
            if new:
                f.write(f'# SphereOS: {lang} ({name}). Glossary: docs/i18n.md\n'
                        'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\n')
            for (ctx, mid), refs in missing:
                f.write(entry(ctx, mid, '', refs))
        print(f'{len(missing)} new entries -> {os.path.relpath(path, ROOT)}')
        return 0
    if a.unused:
        for lang, cat in cats.items():
            for (ctx, mid) in cat:
                if (ctx, mid) not in msgs:
                    print(f'{lang}: {ctx + " | " if ctx else ""}{mid!r}')
        return 0

    bad = 0
    for lang, cat in cats.items():
        missing = {}
        for k, refs in msgs.items():
            if not cat.get(k):
                missing.setdefault(refs[0].split(':')[0], []).append((k, refs[0]))
        n = sum(len(v) for v in missing.values())
        bad += n
        print(f'{lang}: {len(msgs) - n} of {len(msgs)} messages translated')
        if not a.quiet:
            for f, items in sorted(missing.items()):
                print(f'  {f}: {len(items)}')
                for (ctx, mid), ref in items[:200]:
                    print(f'    {ref}: {(ctx + " | ") if ctx else ""}{mid!r}')
    return 1 if bad and a.strict else 0


if __name__ == '__main__':
    sys.exit(main())
