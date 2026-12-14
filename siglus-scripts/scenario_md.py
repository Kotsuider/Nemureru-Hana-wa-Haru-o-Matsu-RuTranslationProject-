import argparse
from collections import Counter
import html
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from siglus_ssu import const
from siglus_ssu.pck import iter_pck_key_items

ROOT = Path(__file__).resolve().parent
SOURCE = ROOT / "profile-default/output_20261208_152426_768122800/decompiled"
TABLES = ROOT / "md"
ORIGINAL = ROOT.parent / "Backup" / "Scene.pck"
SSU = ROOT / ".venv/Scripts/siglus-ssu.exe"
LITERAL = r'"(?:\\.|[^"\\])*"'
NAME = re.compile(r"【([^】]*)】")
CALL = re.compile(r"\b(selbtn|set_title|ruby)\(([^\t\n]*)\)")
MWND_CALL = re.compile(r"\bset_mwnd\(([01])\)")
TOKEN = re.compile(f'{LITERAL}|【[^】]*】')
MWND_LIMITS = {0: 52, 1: 66}
HEADER = "| Row | Kind | Char | Original JP | TL (RU) | TLC |\n"
DIVIDER = "| --- | --- | --- | --- | --- | --- |\n"
ESCAPES = {"\\": "&#92;", "|": "&#124;", "\n": "&#10;", "\r": "&#13;", "\t": "&#9;", " ": "&#32;"}
SS_ESCAPES = {'n': '\n', '"': '"', '\\': '\\'}


def cell(value):
    escaped = html.escape(value, quote=False)
    return "".join(ESCAPES.get(c, c) if c != " " or i == 0 or i == len(escaped) - 1 else c
                   for i, c in enumerate(escaped))


def quote(value):
    return '"' + value.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n') + '"'


def literal(token):
    return re.sub(r'\\(.)', lambda m: SS_ESCAPES[m[1]], token[1:-1])


def scan_fragments(source):
    offset = 0
    for line_number, line in enumerate(source.splitlines(keepends=True), 1):
        char = ""
        if line.lstrip().startswith("//"):
            offset += len(line)
            continue
        counter = 0
        for field in re.finditer(r"[^\t\r\n]+", line):
            value = field[0].strip()
            start = offset + field.start() + len(field[0]) - len(field[0].lstrip())
            name = NAME.fullmatch(value)
            if name:
                char = name[1]
                yield None, "Name", char, char, start, start + len(value)
                continue
            if re.fullmatch(LITERAL, value):
                matches = [(0, len(value), "Text", value)]
            else:
                call = CALL.search(value)
                if not call or any(t.start() < call.start() for t in TOKEN.finditer(value)):
                    continue
                kind = {"selbtn": "Choice", "set_title": "Title", "ruby": "Ruby"}[call[1]]
                matches = [(m.start(), m.end(), kind, m[0])
                           for m in re.finditer(LITERAL, value, re.ASCII)
                           if call.start(2) <= m.start() < call.end(2)]
            for a, b, kind, token in matches:
                counter += 1
                yield f"<{line_number:05d}.{counter}>", kind, char, literal(token), start + a, start + b
        offset += len(line)


def scan(source):
    pending = None
    for entry in scan_fragments(source):
        key, kind, char, original, start, end = entry
        if pending and pending[1] == kind == "Text" and re.fullmatch(
            r"[^\S\n]*nli\(\)[^\S\n]*", source[pending[5]:start]
        ):
            pending = (*pending[:3], pending[3] + original, pending[4], end)
            continue
        if pending:
            yield pending
        pending = entry
    if pending:
        yield pending



def write_table(path, rows):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        out.write(HEADER + DIVIDER)
        for row in rows:
            out.write("| " + " | ".join(cell(t) for t in (*row, "", "")) + " |\n")


def read_table(path, expected):
    pending = {row[0]: row for row in expected}
    translations = {}
    lines = path.read_text(encoding="utf-8-sig").splitlines()
    if lines[:2] != [HEADER.strip(), DIVIDER.strip()]:
        raise ValueError(f"{path}: invalid table header")
    for line in lines[2:]:
        if not line.strip():
            continue
        cells = re.split(r"(?<!\\)\|", line)
        if len(cells) != 8 or cells[0] or cells[-1]:
            raise ValueError(f"{path}: invalid row {line[:100]}")
        row = tuple(html.unescape(c.strip(" ").replace(r"\|", "|")) for c in cells[1:-1])
        key, *_, translation, _ = row
        if pending.pop(key, None) != row[:4]:
            raise ValueError(f"{path}: missing, duplicate or changed original {key}")
        if translation:
            translations[key] = translation
    if pending:
        raise ValueError(f"{path}: missing row {next(iter(pending))}")
    return translations


def text_units(text):
    total = 0
    for ch in text:
        code = ord(ch)
        if code < 0x100 or (0x0400 <= code <= 0x04FF):
            total += 1
        else:
            total += 2
    return total


def wrap_dialogue_fragment(text, cur_len, limit):
    if "\n" in text:
        parts = text.split("\n")
        out = []
        for i, part in enumerate(parts):
            if i > 0:
                cur_len = 0
            wrapped, cur_len = wrap_dialogue_fragment(part, cur_len, limit)
            out.append(wrapped)
        return "\n".join(out), cur_len

    tokens = re.findall(r"\S+\s*|\s+", text)
    if not tokens:
        return text, cur_len

    merged = []
    for tok in tokens:
        if merged and tok.lstrip() in ("—", "–", "-") and merged[-1].endswith(" "):
            merged[-1] += tok
        else:
            merged.append(tok)

    out = []
    for tok in merged:
        if tok.isspace():
            w = text_units(tok)
            if cur_len > 0:
                out.append(tok)
                cur_len += w
            continue
        word_core = tok.rstrip(" ")
        trail = tok[len(word_core):]
        word_w = text_units(word_core)
        trail_w = text_units(trail)
        if cur_len > 0 and cur_len + word_w > limit:
            if out and out[-1].endswith(" "):
                out[-1] = out[-1].rstrip(" ")
            out.append("\n")
            cur_len = 0
        out.append(word_core + trail)
        cur_len += word_w + trail_w
    return "".join(out), cur_len


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["export", "build"])
    parser.add_argument("--tables", type=Path, default=TABLES)
    parser.add_argument("--output", type=Path, default=ROOT / "Scene.translated.pck")
    args = parser.parse_args()
    scenes = {}
    names = set()
    for path in sorted(SOURCE.glob("*.ss")):
        source = path.read_text(encoding="utf-8-sig")
        entries = list(scan(source))
        names.update(row[2] for row in entries if row[1] == "Name")
        scenes[path] = source, entries
    if len(scenes) != 88:
        raise ValueError(f"Expected 88 scenes, found {len(scenes)}")
    name_rows = [(f"<N{i:03d}>", "Name", "", name)
                 for i, name in enumerate(sorted(names), 1)]
    counts = Counter(row[1] for _, entries in scenes.values() for row in entries)
    print(f"{len(scenes)} scripts, {len(names)} distinct names, {dict(counts)}", flush=True)
    name_path = args.tables / "_names.md"
    if args.action == "export":
        args.tables.mkdir(parents=True, exist_ok=True)
        for path, (_, entries) in scenes.items():
            rows = [row[:4] for row in entries if row[0]]
            if rows:
                write_table(args.tables / path.with_suffix(".md").name, rows)
        write_table(name_path, name_rows)
        return

    output = args.output.resolve()
    if output.exists():
        raise FileExistsError(output)
    names_tl = read_table(name_path, name_rows)
    names_tl = {name: names_tl[key] for key, _, _, name in name_rows if key in names_tl}
    for name in names_tl.values():
        if any(c in name for c in "【】\r\n\t"):
            raise ValueError(f"Invalid translated name: {name!r}")

    with tempfile.TemporaryDirectory(prefix="siglus-md-") as work:
        work = Path(work)
        for inc in SOURCE.glob("*.inc"):
            shutil.copyfile(inc, work / inc.name)
        changed = 0
        for path, (source, entries) in scenes.items():
            rows = [row[:4] for row in entries if row[0]]
            translations = read_table(args.tables / path.with_suffix(".md").name, rows) if rows else {}
            wrapped_map = {}
            mwnd = 0
            prev_pos = 0
            last_line_num = None
            cur_len = 0
            for key, kind, _, original, start, end in entries:
                mwnd_hits = MWND_CALL.findall(source[prev_pos:start])
                if mwnd_hits:
                    mwnd = int(mwnd_hits[-1])
                prev_pos = end
                if kind != "Text":
                    continue
                line_num = key[1:6] if key else None
                if line_num != last_line_num:
                    cur_len = 0
                    last_line_num = line_num
                translation = translations.get(key)
                if translation is None or translation == original:
                    continue
                if "\r" in translation or "\t" in translation:
                    raise ValueError(f"{path.name} {key}: unsupported tab or CR")
                limit = MWND_LIMITS.get(mwnd, 52)
                wrapped, cur_len = wrap_dialogue_fragment(
                    translation.replace(r"\n", "\n"), cur_len, limit
                )
                wrapped_map[key] = wrapped

            for key, kind, _, original, start, end in reversed(entries):
                translation = (names_tl if kind == "Name" else wrapped_map if kind == "Text" else translations).get(
                    original if kind == "Name" else key)
                if kind == "Ruby" and translation is None:
                    source = source[:start] + '""' + source[end:]
                    changed += 1
                    continue
                if translation is None or translation == original:
                    continue
                if kind == "Name":
                    replacement = f"【{quote(translation)}】"
                else:
                    if "\r" in translation or "\t" in translation:
                        raise ValueError(f"{path.name} {key}: unsupported tab or CR")
                    replacement = ("\tnli()\t").join(
                        quote(part) for part in translation.replace(r"\n", "\n").split("\n")
                    ) if kind == "Text" else quote(
                        f"- {translation}"
                        if kind == "Title" and translation and not translation.startswith(("-", "—", "－"))
                        else translation
                    )
                source = source[:start] + replacement + source[end:]
                changed += 1
            (work / path.name).write_text(source, encoding="utf-8", newline="\n")
        print(f"Changed script entries: {changed}", flush=True)
        const.set_profile(0)
        keys = list(iter_pck_key_items(ORIGINAL.read_bytes()))
        if not keys:
            raise ValueError(f"No scene encryption key in {ORIGINAL}")
        for _, raw, is_angou in keys:
            name = "\u6697\u53f7.dat" if is_angou else "key.txt"
            (work / name).write_bytes(raw)
        packed = work / "packed.pck"
        subprocess.run([str(SSU), "-c", "--charset", "utf-8",
                        str(work), str(packed)], check=True)
        with output.open("xb") as target, packed.open("rb") as source:
            shutil.copyfileobj(source, target)
        print(output)


if __name__ == "__main__":
    main()
