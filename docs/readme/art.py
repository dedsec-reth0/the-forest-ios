"""Draws the README's header and pipeline pictures: the height map of an invented hill from the launcher (ios/launcher/Launcher/UI/Contours.swift).
    python3 docs/readme/art.py"""
import math, os

HERE = os.path.dirname(os.path.abspath(__file__))
NIGHT, EMBER, TEXT, QUIET, LINE = "#0b1413", "#ff9e4a", "#edf2eb", "#a8bdb3", "#5c8075"
FONT = "-apple-system, BlinkMacSystemFont, 'SF Pro Display', 'Inter', 'Segoe UI', 'Helvetica Neue', Arial, sans-serif"


def height(x, y, aspect):
    def hill(cx, cy, r):
        dx, dy = (x - cx) * min(aspect, 1), (y - cy) / max(aspect, 1)
        return math.exp(-(dx * dx + dy * dy) / (r * r))
    waves = math.sin(x * 9 + math.sin(y * 6) * 1.4) * 0.045 + math.cos(y * 13 - x * 5) * 0.035 + math.sin((x + y) * 21) * 0.012
    return hill(0.66, 0.36, 0.23) * 0.86 + hill(0.20, 0.52, 0.17) * 0.42 + hill(0.92, 0.72, 0.16) * 0.30 + waves + 0.03


def contours(w, h, levels=14, step=10):
    """One SVG path per level: marching squares, the pieces joined into lines."""
    nx, ny = w // step + 2, h // step + 2
    z = [[height(i * step / w, j * step / h, w / h) for i in range(nx)] for j in range(ny)]
    out = []
    for n in range(levels):
        level, links = 0.05 + n * 0.062, {}
        for j in range(ny - 1):
            for i in range(nx - 1):
                p = [(i, j), (i + 1, j), (i + 1, j + 1), (i, j + 1)]
                cut = []
                for e in range(4):
                    a, b = sorted((p[e], p[(e + 1) % 4]))
                    za, zb = z[a[1]][a[0]], z[b[1]][b[0]]
                    if (za < level) != (zb < level):
                        t = (level - za) / (zb - za)
                        cut.append((round((a[0] + (b[0] - a[0]) * t) * step, 1), round((a[1] + (b[1] - a[1]) * t) * step, 1)))
                for a, b in zip(cut[::2], cut[1::2]):
                    links.setdefault(a, []).append(b)
                    links.setdefault(b, []).append(a)
        d = ""
        while links:
            at = next((k for k, v in links.items() if len(v) == 1), next(iter(links)))
            line = [at]
            while links.get(at):
                to = links[at].pop()
                links[to].remove(at)
                if not links[at]: del links[at]
                at = to
                line.append(at)
            links.pop(at, None)
            d += "M" + "L".join(f"{x:g} {y:g}" for x, y in line)
        out.append(d)
    return out


def header(name, title, sub, lines, pills):
    w, h, n = 1280, 520, 14
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" font-family="{FONT}">',
         f"<title>{title}: {lines[0]} {lines[1]}</title>",
         f'<defs><clipPath id="c"><rect width="{w}" height="{h}" rx="28"/></clipPath>',
         '<linearGradient id="g" x1="0" x2="1"><stop offset=".3" stop-color="#fff" stop-opacity=".10"/><stop offset=".56" stop-color="#fff"/></linearGradient>',
         f'<mask id="m"><rect width="{w}" height="{h}" fill="url(#g)"/></mask></defs>',
         f'<g clip-path="url(#c)"><rect width="{w}" height="{h}" fill="{NIGHT}"/><g mask="url(#m)" fill="none" stroke-linejoin="round">']
    for i, d in enumerate(contours(w, h)):
        width = 2.4 if i % 4 == 0 else 1.4
        a, b = 0.04 + i * 0.035, 0.09 + i * 0.035  # lit one after the other, from the foot to the top, like the download in the launcher
        s.append(f'<path d="{d}" stroke="{LINE}" stroke-opacity=".38" stroke-width="{width}"/>')
        s.append(f'<path d="{d}" stroke="{EMBER}" stroke-width="{width + .5}"><animate attributeName="stroke-opacity" values="0;0;1;1;0" '
                 f'keyTimes="0;{a:.3f};{b:.3f};.92;1" dur="12s" repeatCount="indefinite"/></path>')
    s.append("</g>")
    s.append(f'<text x="72" y="112" font-size="40" font-weight="600" font-stretch="expanded" fill="{TEXT}">{title}</text>')
    s.append(f'<text x="73" y="146" font-size="20" fill="{QUIET}">{sub}</text>')
    s.append(f'<text x="70" y="290" font-size="62" font-weight="700" letter-spacing="-1.2" fill="{TEXT}">{lines[0]}</text>')
    s.append(f'<text x="70" y="362" font-size="62" font-weight="700" letter-spacing="-1.2" fill="{EMBER}">{lines[1]}</text>')
    x = 72
    for p in pills:
        pw = round(len(p) * 10.2 + 40)
        s.append(f'<rect x="{x}" y="412" width="{pw}" height="44" rx="22" fill="#fff" fill-opacity=".09"/>'
                 f'<text x="{x + pw / 2}" y="440" font-size="18" font-weight="500" text-anchor="middle" fill="{TEXT}">{p}</text>')
        x += pw + 12
    s.append("</g></svg>\n")
    open(os.path.join(HERE, name), "w").write("\n".join(s))


def pipeline(name, title, rows):
    w, rowh = 1280, 150
    h = 40 + rowh * len(rows)
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" font-family="{FONT}"><title>{title}</title>',
         f'<rect width="{w}" height="{h}" rx="28" fill="{NIGHT}"/>']
    for r, (label, boxes) in enumerate(rows):
        y = 40 + r * rowh
        s.append(f'<text x="48" y="{y + 60}" font-size="21" font-weight="600" fill="{QUIET}">{label}</text>')
        gap, x0 = 44, 220
        bw = (w - 48 - x0 - gap * (len(boxes) - 1)) / len(boxes)
        for i, (top, low) in enumerate(boxes):
            x, last = x0 + i * (bw + gap), i == len(boxes) - 1
            fill = f'fill="{EMBER}"' if last else 'fill="#fff" fill-opacity=".08"'
            s.append(f'<rect x="{x:.0f}" y="{y}" width="{bw:.0f}" height="108" rx="20" {fill}/>')
            s.append(f'<text x="{x + bw / 2:.0f}" y="{y + 49}" font-size="22" font-weight="600" text-anchor="middle" fill="{NIGHT if last else TEXT}">{top}</text>')
            s.append(f'<text x="{x + bw / 2:.0f}" y="{y + 77}" font-size="16" text-anchor="middle" fill="{NIGHT if last else QUIET}">{low}</text>')
            if not last:
                ax = x + bw + 9
                s.append(f'<path d="M{ax:.0f} {y + 54}h24m-8 -8l8 8l-8 8" fill="none" stroke="{EMBER}" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"/>')
    s.append("</svg>\n")
    open(os.path.join(HERE, name), "w").write("\n".join(s))


header("header.en.svg", "The Forest", "Unofficial port for iPhone", ["The PC game,", "native on iPhone."], ["No emulator", "No JIT", "Your own copy"])
header("header.ru.svg", "The Forest", "Неофициальный порт для iPhone", ["Игра с ПК,", "родная для iPhone."], ["Без эмулятора", "Без JIT", "Своя копия игры"])
pipeline("pipeline.en.svg", "How the port works", [
    ("Game", [("TheForest32.exe", "Unity, Mono, FMOD"), ("C source", "recompiled on your Mac"), ("arm64", "ordinary app code")]),
    ("Scripts", [("C# of the game", "compiled by its own Mono"), ("C, or interpreter", "no JIT memory needed"), ("arm64", "ordinary app code")]),
    ("Picture", [("Direct3D 9", "calls of the game"), ("DXVK", "to Vulkan"), ("MoltenVK", "to Metal"), ("Metal", "iPhone GPU")])])
pipeline("pipeline.ru.svg", "Как устроен порт", [
    ("Игра", [("TheForest32.exe", "Unity, Mono, FMOD"), ("Код на C", "перевод на вашем Mac"), ("arm64", "обычный код приложения")]),
    ("Скрипты", [("C# игры", "его собирает её Mono"), ("C или интерпретатор", "память для JIT не нужна"), ("arm64", "обычный код приложения")]),
    ("Картинка", [("Direct3D 9", "вызовы игры"), ("DXVK", "в Vulkan"), ("MoltenVK", "в Metal"), ("Metal", "графика iPhone")])])
