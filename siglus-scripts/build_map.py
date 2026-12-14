import argparse
from collections import Counter, defaultdict
from html import escape
import json
from pathlib import Path
import re

from scenario_md import SOURCE, scan

ROOT = Path(__file__).resolve().parent
STRING = r'"(?:\\.|[^"\\])*"'
TOKEN = re.compile(STRING + r"|【[^】]*】|//.*")
CALL = re.compile(r"(?<![.\w])(farcall|farjump|jump)\s*\(")
LABEL = re.compile(r"^\s*#([\w]+)\s*$")
LOCAL = re.compile(r"\b(goto|gosub)\s+#([\w]+)")
FLOW = re.compile(
    r"\b(?:if|elseif|else|switch|case|returnmenu|return|goto|gosub|selbtn)\b"
    r"|(?<!\w)[gcf]\[\d+\]\s*=(?!=)"
)
CASE = re.compile(r"\bcase\((\d+)\)\s+(?:goto #([\w]+)|(returnmenu)\(\))")


def mask(line):
    return TOKEN.sub(lambda match: " " * len(match[0]), line)


def decode(literal):
    pairs = {"n": "\n", '"': '"', "\\": "\\"}
    return re.sub(r"\\(.)", lambda m: pairs.get(m[1], m[0]), literal[1:-1])


def parse(path):
    source = path.read_text(encoding="utf-8-sig")
    counts = Counter(entry[1] for entry in scan(source))
    script = {
        "source": path.relative_to(ROOT).as_posix(), "counts": dict(counts),
        "labels": {}, "calls": [], "local": [], "choices": [], "flow": {}, "titles": [],
    }
    block = None
    for number, line in enumerate(source.splitlines(), 1):
        code = mask(line)
        label = LABEL.fullmatch(code)
        if label:
            block = label[1]
            script["labels"][block] = number
        calls = list(CALL.finditer(code))
        for call in calls:
            tail = line[call.end():]
            target = re.match(rf"\s*({STRING})\s*(?:,\s*(\d+)(?=\s*[,)]))?", tail)
            if not target:
                raise ValueError(f"{path.name}:{number}: dynamic target: {line}")
            script["calls"].append({
                "line": number, "block": block, "op": call[1],
                "target": decode(target[1]).lower(),
                "entry": f"z{int(target[2] or 0):02d}",
                "implicit_entry": target[2] is None,
            })
        for match in LOCAL.finditer(code):
            script["local"].append({
                "line": number, "op": match[1], "target": match[2], "block": block,
            })
        menu = re.search(r"\bselbtn\(", code)
        if menu:
            args = line[menu.end():code.index(")", menu.end())]
            script["choices"].append({
                "line": number, "block": block,
                "options": [decode(m[0]) for m in re.finditer(STRING, args)],
            })
        for instruction in re.finditer(r"\bset_title\(", code):
            title = re.match(STRING, line[instruction.end():])
            if title:
                script["titles"].append({"line": number, "text": decode(title[0])})
        if label or calls or FLOW.search(code):
            script["flow"][number] = line.strip().replace("\t", "    ")
    lines = source.splitlines()
    for menu in script["choices"]:
        count = len(menu["options"])
        cases = []
        for line in lines[menu["line"]:]:
            cases.extend(CASE.finditer(mask(line)))
            if len(cases) >= count:
                break
        if [int(m[1]) for m in cases] != list(range(count)):
            raise ValueError(f"{path.name}:{menu['line']}: switch does not match choices")
        menu["targets"] = [m[2] or m[3] for m in cases]
    return script


def q(value):
    return json.dumps(value, ensure_ascii=False)


def md(value):
    return value.replace("|", "&#124;").replace("\n", "↵")


def code(value):
    return "`" + md(value) + "`"


def write(path, value):
    path.write_text(value, encoding="utf-8", newline="\n")


def details(name, script, incoming, labelled, output):
    table = ROOT / "md" / f"{name}.md"
    source_path = Path("..", "..", script["source"])
    lines = [
        f"# {name}", "",
        f"[Сценарий SS]({source_path.as_posix()})"
        + (f" · [Таблица перевода](../../md/{name}.md)" if table.exists() else ""),
        "", f"Фрагментов текста в MD: {script['counts'].get('Text', 0)}.", "",
    ]
    if incoming:
        lines.extend(["## Входящие вызовы", ""])
        for src, call in incoming:
            lines.append(f"- [{src}:{call['line']}]({src}.md#l{call['line']})"
                         f" · {code(call['op'])} → [#{call['entry']}](#l{script['labels'][call['entry']]})")
        lines.append("")
    if script["choices"]:
        lines.extend(["## Выборы", "", "| Строка SS | Вариант | Переход |",
                      "| ---: | --- | --- |"])
        for menu in script["choices"]:
            for option, target in zip(menu["options"], menu["targets"], strict=True):
                target_link = (f"[#{target}](#l{script['labels'][target]})"
                               if target in script["labels"] else code(target))
                lines.append(f"| [{menu['line']}](#l{menu['line']}) | {md(option)} | {target_link} |")
        lines.append("")
    lines.extend(["## Управление сценарием", "",
                  "| Строка SS | Команда | Цели |", "| ---: | --- | --- |"])
    for number, command in script["flow"].items():
        targets = []
        for call in script["calls"]:
            if call["line"] == number:
                target = call["target"]
                entry = call["entry"]
                targets.append(f"[{target} #{entry}]({target}.md#l{labelled[target][entry]})")
        for jump in script["local"]:
            if jump["line"] == number:
                target = jump["target"]
                targets.append(f"[#{target}](#l{script['labels'][target]})")
        lines.append(f'| <a id="l{number}"></a>{number} | {code(command)} | {", ".join(targets)} |')
    if script["titles"]:
        lines.extend(["", "## Заголовки сцен", "", "| Строка SS | Заголовок |",
                      "| ---: | --- |"])
        lines.extend(f"| {item['line']} | {md(item['text'])} |" for item in script["titles"])
    write(output / "scripts" / f"{name}.md", "\n".join(lines) + "\n")


def full_dot(scripts, output):
    lines = ['digraph Scripts {', '  graph [rankdir=LR, charset="UTF-8"];',
             '  node [shape=box];']
    for name in scripts:
        lines.append(f'  {q(name)} [URL={q(f"scripts/{name}.md")}];')
    edges = defaultdict(list)
    for name, script in scripts.items():
        for call in script["calls"]:
            edges[name, call["target"], call["op"]].append(f"{call['entry']}@{call['line']}")
    for (name, target, op), locations in edges.items():
        label = q(op + " " + ", ".join(locations))
        style = "dashed" if op == "farcall" else "solid"
        lines.append(f"  {q(name)} -> {q(target)} [label={label}, style={style}];")
    write(output / "graph.dot", "\n".join([*lines, "}"]) + "\n")


def route_diagram(output, scripts):
    # x, y, width, heading, body, entry line in the story dispatcher
    nodes = {
        "start": (445, 96, 390, "Вход в seen2000", ["Титульное меню или _start"], 2),
        "common": (445, 196, 390, "Общая часть", ["seen2001 → seen2002 → seen2003", "Развилка «Продолжать сопротивляться?»"], 133),
        "give_up": (25, 303, 275, "Отказ от сопротивления", ["seen2003 → seen2004 → seen2011", "g[9] = 1 · возврат в меню"], 142),
        "walk": (445, 312, 390, "Меню прогулки", ["seen2004 → seen2005 → seen2006", "Варианты зависят от g[5] и g[6]"], 184),
        "solo": (25, 510, 275, "Одиночная прогулка", ["seen2500 → seen2501 → seen2502", "g[7] = 1 · возврат в меню"], 385),
        "yoko": (320, 510, 295, "Ёко", ["seen2010 → seen2200–2206", "seen6200 → эпилог · g[5] = 1"], 311),
        "ichika": (635, 510, 295, "Ичика", ["seen2010 → seen2300–2307", "seen6300 перед эпилогом · g[6] = 1"], 348),
        "shiro": (950, 510, 305, "Щиро", ["seen2100–2109 → seen6100", "g[4] = 1 · выбор о пробуждении"], 272),
        "sleep": (625, 710, 235, "Не просыпаться", ["Возврат в меню"], 307),
        "wake": (920, 710, 335, "Проснуться", ["seen2600–2626 → seen6400 → эпилог", "g[8] = 1 · возврат в меню"], 394),
    }
    # The route boxes are stable across runs so team links and comparisons are easy to read.
    edges = [
        ("start", "common", "новая игра", "M640 166 V196", 654, 183),
        ("common", "give_up", "перестать сопротивляться", "M445 247 H162 V303", 180, 238),
        ("common", "walk", "сопротивляться", "M640 282 V312", 654, 301),
        ("walk", "solo", "Ёко или Ичика завершены", "M500 398 V430 H162 V510", 71, 462),
        ("walk", "yoko", "всегда", "M566 398 V453 H467 V510", 482, 480),
        ("walk", "ichika", "всегда", "M714 398 V453 H782 V510", 797, 480),
        ("walk", "shiro", "Ёко и Ичика завершены", "M780 398 V430 H1102 V510", 1015, 462),
        ("shiro", "sleep", "не просыпаться", "M1030 596 V648 H743 V710", 758, 676),
        ("shiro", "wake", "проснуться", "M1145 596 V666 H1087 V710", 1101, 684),
    ]

    dot = ['digraph Routes {', '  graph [rankdir=TB, charset="UTF-8"];',
           '  node [shape=box];']
    svg = [
        '<svg xmlns="http://www.w3.org/2000/svg" width="1280" height="850" viewBox="0 0 1280 850" role="img" aria-labelledby="title">',
        '<title id="title">Ветки и концовки Spring Come</title>',
        '<defs><marker id="arrow" markerWidth="8" markerHeight="8" refX="8" refY="4" orient="auto" markerUnits="userSpaceOnUse"><path d="M0 0 L8 4 L0 8 Z" fill="#435776"/></marker></defs>',
        '<style>text{font-family:Segoe UI,Arial,sans-serif;fill:#16263b}.heading{font-size:30px;font-weight:650}.sub{font-size:15px;fill:#435776}.node-title{font-size:17px;font-weight:650}.node-body{font-size:14px}.edge-label{font-size:13px;font-weight:600;paint-order:stroke;stroke:#f2f6fb;stroke-width:6px;stroke-linejoin:round}a:hover rect{stroke:#2a5ca4;stroke-width:3px}</style>',
        '<rect width="1280" height="850" fill="#f2f6fb"/>',
        '<text class="heading" x="30" y="46">Ветки и концовки Spring Come</text>',
        '<text class="sub" x="30" y="71">Нажмите на блок, чтобы открыть его в карте скрипта. g[n] — флаг завершения.</text>',
    ]
    for src, dst, label, path, tx, ty in edges:
        dot.append(f"  {src} -> {dst} [label={q(label)}];")
        svg.append(f'<path d="{path}" fill="none" stroke="#435776" stroke-width="2" marker-end="url(#arrow)"/>')
        if src != "start":
            svg.append(f'<text class="edge-label" x="{tx}" y="{ty}">{escape(label)}</text>')
    for key, (x, y, width, title, body, line) in nodes.items():
        if line not in scripts["seen2000"]["flow"]:
            raise ValueError(f"Unknown route anchor: {key}: {line}")
        href = f"scripts/seen2000.md#l{line}"
        dot.append(f"  {key} [label={q(chr(10).join([title, *body]))}, URL={q(href)}];")
        height = 86 if len(body) == 2 else 70
        color = "#deebfa" if key in {"start", "common", "walk"} else "#ffffff"
        svg.extend([
            f'<a href="{href}"><rect x="{x}" y="{y}" width="{width}" height="{height}" rx="10" fill="{color}" stroke="#8ba0bc" stroke-width="1.5"/>',
            f'<text class="node-title" x="{x + 15}" y="{y + 28}">{escape(title)}</text>',
            *(f'<text class="node-body" x="{x + 15}" y="{y + 51 + i * 19}">{escape(text)}</text>'
              for i, text in enumerate(body)),
            '</a>',
        ])
    svg.append('<a href="routes.md"><text class="sub" x="30" y="820">Подробный маршрут, условия выборов и входы в эпилоги →</text></a>')
    write(output / "visual.dot", "\n".join([*dot, "}"]) + "\n")
    write(output / "scenarios.svg", "\n".join([*svg, "</svg>"]) + "\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=ROOT / "map")
    out = parser.parse_args().output
    scripts = {path.stem.lower(): parse(path) for path in sorted(SOURCE.glob("*.ss"))}
    if len(scripts) != 88:
        raise ValueError(f"Expected 88 script files, got {len(scripts)}")
    labels = {name: script["labels"] for name, script in scripts.items()}
    incoming = defaultdict(list)
    for name, script in scripts.items():
        for call in script["calls"]:
            if call["entry"] not in labels.get(call["target"], {}):
                raise ValueError(f"{name}:{call['line']}: unresolved call {call}")
            incoming[call["target"]].append((name, call))
        for jump in script["local"]:
            if jump["target"] not in labels[name]:
                raise ValueError(f"{name}:{jump['line']}: unresolved local transfer {jump}")

    (out / "scripts").mkdir(parents=True, exist_ok=True)
    for name, script in scripts.items():
        details(name, script, incoming[name], labels, out)
    full_dot(scripts, out)
    route_diagram(out, scripts)
    if out.resolve() != (ROOT / "map").resolve():
        write(out / "routes.md", (ROOT / "map/routes.md").read_text(encoding="utf-8-sig"))
    calls = sum(len(script["calls"]) for script in scripts.values())
    local = sum(len(script["local"]) for script in scripts.values())
    menus = sum(len(script["choices"]) for script in scripts.values())
    options = sum(len(menu["options"]) for script in scripts.values() for menu in script["choices"])
    stats = dict(scripts=len(scripts), calls=calls, local_transfers=local,
                 menus=menus, options=options)
    write(out / "analysis.json", json.dumps({"stats": stats, "scripts": scripts},
                                            ensure_ascii=False, indent=2) + "\n")
    lines = [
        "# Карта сценариев Spring Come", "",
        "[Ветки и концовки](routes.md) · [Схема SVG](scenarios.svg) · "
        "[Полный граф DOT](graph.dot) · [Данные JSON](analysis.json)", "",
        f"Разобрано {len(scripts)} скриптов, {calls} межсценовых переходов и вызовов, "
        f"{local} локальных переходов, {menus} меню выбора и {options} вариантов. "
        "Все цели сверены с метками в декомпилированных SS.", "",
        "Числа после #z соответствуют аргументам Siglus в десятичной системе. "
        "В ссылках после двоеточия указана строка SS. "
        "После `farcall` выполнение возвращается к вызывающему скрипту; `jump` передаёт управление без возврата. "
        "Таблица перечисляет места вызова. Условия основных веток разобраны отдельно.", "",
        "| Скрипт | Фрагментов MD | Входящие | Исходящие |", "| --- | ---: | --- | --- |",
    ]
    for name, script in scripts.items():
        sources = list(dict.fromkeys(src for src, _ in incoming[name]))
        destinations = list(dict.fromkeys(call["target"] for call in script["calls"]))
        links = lambda names: ", ".join(f"[{n}](scripts/{n}.md)" for n in names)
        lines.append(f"| [{name}](scripts/{name}.md) | {script['counts'].get('Text', 0)} | "
                     f"{links(sources)} | {links(destinations)} |")
    write(out / "index.md", "\n".join(lines) + "\n")
    print(stats)


if __name__ == "__main__":
    main()
