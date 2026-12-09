"""Render original diagrams of the 32 DX7 signal paths used by the Volca FM2."""
from math import hypot
from PIL import Image, ImageDraw

# DX7 algorithms, 1-based. Each digit chain runs from modulator to carrier.
# Yamaha DX7 Operating Manual, Algorithms chart, cross-checked with:
# https://cycfi.github.io/q/q/v1.6/reference/synth/fm/fm_routing.html
# Feedback endpoints are listed in signal direction, including the two
# feedback paths that span multiple operators (4 and 6).
ALGORITHMS = (
    ("21 6543", 66), ("21 6543", 22), ("321 654", 66), ("321 654", 46),
    ("21 43 65", 66), ("21 43 65", 56), ("21 43 653", 66), ("21 43 653", 44),
    ("21 43 653", 22), ("321 54 64", 33), ("321 54 64", 66), ("21 43 53 63", 22),
    ("21 43 53 63", 66), ("21 43 54 64", 66), ("21 43 54 64", 22), ("21 31 51 43 65", 66),
    ("21 31 51 43 65", 22), ("21 31 41 654", 33), ("321 64 65", 66), ("31 32 54 64", 33),
    ("31 32 64 65", 33), ("21 63 64 65", 66), ("1 32 64 65", 66), ("1 2 63 64 65", 66),
    ("1 2 3 64 65", 66), ("1 32 54 64", 66), ("1 32 54 64", 33), ("21 543 6", 55),
    ("1 2 43 65", 66), ("1 2 543 6", 55), ("1 2 3 4 65", 66), ("1 2 3 4 5 6", 66),
)

WIDTH, HEIGHT = 278, 318
CARD = "#251015"
TEXT = "#fff1ee"
CARRIER = "#962e43"
MODULATOR = "#34404c"
MUTED = "#d9bebc"


def topology(chains):
    paths = [tuple(map(int, p)) for p in chains.split()]
    return sorted({(src, dst) for p in paths for src, dst in zip(p, p[1:])})


def arrow(draw, start, end):
    x, y = end
    dx, dy = x - start[0], y - start[1]
    length = hypot(dx, dy)
    dx, dy = dx / length, dy / length
    draw.line((start, end), fill=MUTED, width=2)
    draw.polygon((end, (x - dx*8 - dy*4, y - dy*8 + dx*4),
                  (x - dx*8 + dy*4, y - dy*8 - dx*4)), fill=MUTED)


def build_routing(output, caption):
    for number, (chains, feedback) in enumerate(ALGORITHMS, 1):
        edges = topology(chains)
        ranks = {op: 0 for op in range(1, 7)}
        for src, dst in edges:
            ranks[src] = max(ranks[src], ranks[dst] + 1)
        locations = {}
        for rank in range(max(ranks.values()) + 1):
            row = [op for op, depth in ranks.items() if depth == rank]
            for column, op in enumerate(row):
                locations[op] = ((column+1) * WIDTH // (len(row)+1), 204-rank*45)
        image = Image.new("RGB", (WIDTH, HEIGHT), CARD)
        draw = ImageDraw.Draw(image)
        draw.rounded_rectangle((1, 1, WIDTH-2, HEIGHT-2), radius=13, outline="#75414d", width=2)
        caption(draw, (WIDTH//2, 23), f"Algorithm {number}", 20)
        for src, dst in edges:
            x, y = locations[src]
            px, py = locations[dst]
            arrow(draw, (x, y+14), (px, py-14))
        outputs = [locations[op][0] for op in ranks if ranks[op] == 0]
        for x in outputs:
            draw.line((x, 218, x, 230), fill=MUTED, width=2)
        draw.line((min(outputs + [139]), 230, max(outputs + [139]), 230), fill=MUTED, width=2)
        arrow(draw, (139, 230), (139, 242))
        caption(draw, (139, 255), "Audio out", 16)
        for op, (x, y) in locations.items():
            draw.rounded_rectangle((x-17, y-14, x+17, y+14), radius=5,
                                   fill=MODULATOR if ranks[op] else CARRIER)
            caption(draw, (x, y), str(op), 18)
        draw.rounded_rectangle((20, 273, 33, 286), radius=3, fill=CARRIER)
        caption(draw, (70, 280), "Carrier", 14)
        draw.rounded_rectangle((120, 273, 133, 286), radius=3, fill=MODULATOR)
        caption(draw, (184, 280), "Modulator", 14)
        src, dst = divmod(feedback, 10)
        feedback_text = f"Feedback  OP {src} ↻" if src == dst else f"Feedback  OP {src} → OP {dst}"
        caption(draw, (139, 302), feedback_text, 15, MUTED)
        image.save(output / f"routing-{number:02}.png")
