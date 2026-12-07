"""Build the four MPC touchscreen pages from the fixed VST parameter indices."""
import json
import sys
from PIL import Image, ImageDraw, ImageFont
from pathlib import Path

PITCH_FIRST = 5
DEFAULT, FOLLOW = 460, 461
SLOT, SAVE, LOAD, STATUS = range(465, 469)
PITCH_NAMES = tuple("C C# D D# E F F# G G# A A# B".split())
INFO = {"version": 1, "type": "CompleteDescription"}


def handle(index):
    return f"Parameter {index}"


def style(size, colour="fffff2fc", justify="horizontallyCentred"):
    return {"version": 1, "font": {"version": 1, "name": "Titillium Web",
            "style": "SemiBold", "height": size}, "colour": colour,
            "justification": f"{justify} verticallyCentred", "case": "Original"}


def entry(name, kind, data, rect, *, focus="No", binds=(), when="Always", invalid=()):
    bounds = {"version": 2 if invalid else 1, "acceptsHWFocus": focus,
              "showWhenDataModelInvalid": "Hide" if invalid else "Show",
              "whenVisible": when, "boundsType": "Absolute", "bounds": rect}
    if invalid:
        bounds["additionalInvalidatingHandles"] = list(invalid)
    return {"version": 2, "componentData": {"version": 1, "name": name, "type": kind, "data": data},
            "handle remapping": {"version": 1, "map": [{"key": k, "value": v} for k, v in binds]},
            "bounds": bounds}


def definition(children, background="ff000000"):
    colour = {"version": 1, "colour": background, "image": ""}
    return {"version": 2, "actions": [],
            "backgroundData": {"version": 1, "focussed": colour, "unfocussed": colour},
            "ignoreMousePresses": False, "disableCoarseDataWheel": True, "componentsData": children}


def focus_ring(rect):
    return entry("Focus", "Focus", {"version": 1, "backgroundColour": "00000000",
                 "outlineColour": "ffff39c7", "backgroundInset": 2.0, "outlineThickness": 3.0},
                 rect, when="WhenFocussed")


def value_slot(name, width, height, offset=0):
    value = entry("Wheel value", "Knob", {"version": 4, "knobType": "ValueSlider",
                  "textStyle": style(42), "dragOrientation": "Vertical", "handleName": "Data"},
                  f"{offset} 0 {width - offset} {height}")
    return {"key": name, "value": definition([focus_ring(f"0 0 {width} {height}"), value], "ff20171f")}


def font(size):
    return ImageFont.truetype("DejaVuSans-Bold.ttf", size)


def caption(draw, xy, text, size=24, colour="#fff2fc"):
    draw.text(xy, text, fill=colour, font=font(size), anchor="mm")


def assets(output):
    # Text baked into the background and buttons stays visible on the original Live.
    for on in (False, True):
        image = Image.new("RGB", (77, 72), "#a00078" if on else "#302a30")
        caption(ImageDraw.Draw(image), (38, 36), "ON" if on else "OFF", 22)
        image.save(output / ("on.png" if on else "off.png"))
    outline = Image.new("RGBA", (215, 72))
    ImageDraw.Draw(outline).rectangle((1, 1, 213, 70), outline="#ff39c7", width=4)
    outline.save(output / "selected.png")
    Image.new("RGB", (292, 5), "#ff9be6").save(output / "play.png")


def image_widget(name, filename, rect, **kwargs):
    data = {"version": 2, "imageType": "Regular", "colour": "0", "image": filename}
    return entry(name, "Image", data, rect, **kwargs)


def page(first, tab, output):
    page_img = Image.new("RGB", (1280, 628), "#000000")
    paint = ImageDraw.Draw(page_img)
    select = handle(453 + tab)
    slots = []
    for title, x, text_x, idx in (("Sequence length", 192, 101, 1), ("Gate", 378, 336, 3),
                                   ("Default pitch", 644, 557, DEFAULT)):
        caption(paint, (text_x, 41), title, 21)
        slots.append(entry(title, "Value", {"version": 1, "handleName": "Data"},
                           f"{x} 12 100 58", focus="Yes", binds=(("Data", handle(idx)),)))
    caption(paint, (818, 41), "Playing", 22)
    slots.append(entry("Playback position", "Label", {"version": 1, "textStyle": style(34, "ffff9be6"),
                       "type": "Value", "handleName": handle(4)}, "874 10 150 60"))
    caption(paint, (1142, 41), f"Page {tab + 1} / 4", 25)
    slots.append(momentary(output, "Use Default", "use-default", FOLLOW + tab, 193, 456, 193, 54))

    if tab < 3:
        label = f"Copy to Page {tab + 2}"
        images = []
        for state, colour in (("idle", "#302a30"), ("pressed", "#a00078")):
            filename = f"copy-{tab + 2}-{state}.png"
            button = Image.new("RGB", (286, 54), colour)
            ink = ImageDraw.Draw(button)
            ink.rectangle((1, 1, 284, 52), outline="#ff39c7", width=2)
            caption(ink, (143, 27), label, 24)
            button.save(output / filename)
            images.append(filename)
        switch = {"version": 2, "onImage": images[1], "offImage": images[0], "buttonId": 1,
                  "numButtonsInGroup": 1, "handleName": f"ResetOnGestureEnd/{handle(457 + tab)}",
                  "gestureBehaviour": "Instant"}
        slots.append(entry(label, "Button", switch, "974 456 286 54"))

    for cell in range(16):
        step = first + cell
        pitch = PITCH_FIRST + step * 2
        x, y = 16 + cell % 4 * 316, 88 + cell // 4 * 94
        # A tap selects the cell and gives its pitch parameter hardware focus.
        # No button or label covers the cell's touch handler.
        body = definition([
            entry("Step number", "Label", {"version": 1, "textStyle": style(24, "ffd4c5d1"),
                  "type": "Text", "handleName": "Invalid", "text": f"{step + 1:02d}"}, "4 0 62 72"),
            entry("Pitch value", "Pitch display", {"version": 1, "handleName": "Data"}, "60 0 144 72"),
            image_widget("Selected outline", "selected.png", "0 0 215 72",
                         invalid=(f"IndexedEnabling/{cell}/16/{select}",))
        ], "ff20171f")
        body["actions"] = [{"version": 1, "onAction": "Mouse Down", "handler": "Toggle Switch",
                            "handleName": handle(389 + step), "additionalData": ""}]
        components.append({"key": f"Cell{step}", "value": body})
        slots.append(entry(f"Pitch {step+1}", f"Cell{step}", {"version": 1, "handleName": "Data"},
                           f"{x} {y} 215 72", focus="Yes", binds=(("Data", handle(pitch)),)))
        switch = {"version": 2, "onImage": "on.png", "offImage": "off.png", "buttonId": 1,
                  "numButtonsInGroup": 1, "handleName": handle(pitch+1), "gestureBehaviour": "Instant"}
        slots.append(entry(f"Enable {step+1}", "Button", switch, f"{x+219} {y} 77 72", focus="Yes"))
        slots.append(image_widget("Playing marker", "play.png", f"{x} {y+74} 296 5",
                                  invalid=(f"IndexedEnabling/{step+1}/66/Parameter 4",)))
        show = (f"IndexedEnabling/{cell}/16/{select}",)
        slots.append(entry("Selected step", "Label", {"version": 1, "textStyle": style(29, "ffff39c7"),
                           "type": "Text", "handleName": "Invalid", "text": f"Step {step+1}"},
                           "16 465 160 49", invalid=show))
        for column, idx in enumerate([pitch, *range(133 + 4*step, 137 + 4*step)]):
            slots.append(entry("Edit selected step", "Editor", {"version": 1, "handleName": "Data"},
                               f"{16 + 252*column} 547 238 68", focus="Yes",
                               binds=(("Data", handle(idx)),), invalid=show))
    for i, title in enumerate(("Pitch", "Velocity", "Trigger chance", "Octave up chance", "Octave down chance")):
        caption(paint, (135+252*i, 526), title, 22)
    filename = f"page-{tab+1}.png"
    page_img.save(output / filename)
    root = definition(slots)
    for bg in ("focussed", "unfocussed"):
        root["backgroundData"][bg]["image"] = filename
    return {"version": 1, "tabName": f"{first+1}-{first+16}", "fnKeyIndex": tab, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": []}


def momentary(output, label, stem, index, x, y, width, height):
    for state, color in (("off", "#302a30"), ("on", "#a00078")):
        button = Image.new("RGB", (width, height), color)
        ink = ImageDraw.Draw(button)
        ink.rectangle((1, 1, width-2, height-2), outline="#ff39c7", width=2)
        caption(ink, (width//2, height//2), label, 22)
        button.save(output / f"{stem}-{state}.png")
    data = {"version": 2, "onImage": f"{stem}-on.png", "offImage": f"{stem}-off.png",
            "buttonId": 1, "numButtonsInGroup": 1, "handleName": f"ResetOnGestureEnd/{handle(index)}",
            "gestureBehaviour": "Instant"}
    return entry(label, "Button", data, f"{x} {y} {width} {height}")


def patterns_page(output):
    image = Image.new("RGB", (1280, 628), "#000000")
    paint = ImageDraw.Draw(image)
    caption(paint, (640, 78), "Vulquencer Patterns", 42)
    caption(paint, (554, 188), "Slot", 27)
    caption(paint, (640, 540), "Save replaces the selected slot on the plugin drive.", 21)
    children = [
        entry("Pattern slot", "Value", {"version": 1, "handleName": "Data"}, "608 157 100 58",
              focus="Yes", binds=(("Data", handle(SLOT)),)),
        momentary(output, "Save Pattern", "save-pattern", SAVE, 294, 264, 284, 80),
        momentary(output, "Load Pattern", "load-pattern", LOAD, 701, 264, 284, 80),
        entry("Pattern status", "Label", {"version": 1, "textStyle": style(31, "ffff9be6"),
              "type": "Value", "handleName": handle(STATUS)}, "370 380 540 72"),
    ]
    image.save(output / "patterns.png")
    root = definition(children)
    for bg in ("focussed", "unfocussed"):
        root["backgroundData"][bg]["image"] = "patterns.png"
    return {"version": 1, "tabName": "Patterns", "fnKeyIndex": 4, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": []}


components = []


def build(output):
    output.mkdir(parents=True, exist_ok=True)
    components[:] = [value_slot("Value", 100, 58), value_slot("Editor", 238, 68)]
    pitch_display = value_slot("Pitch display", 144, 72)
    pitch_display["value"]["ignoreMousePresses"] = True
    components.append(pitch_display)
    assets(output)
    notes = [f"{PITCH_NAMES[n % 12]}{n // 12 - 2}" for n in range(128)]
    percentages = [f"{i}%" for i in range(101)]
    replacements = {1: list(map(str, range(1, 65))), 3: percentages[1:],
                    4: ["--", *map(str, range(1, 65)), "No MIDI"]}
    for step in range(64):
        replacements[5 + step * 2] = notes
        replacements[6 + step * 2] = ["Off", "On"]
        replacements[133 + step * 4] = list(map(str, range(1, 128)))
        for i in (1, 2, 3):
            replacements[133 + step * 4 + i] = percentages
    for tab in range(4):
        replacements[453 + tab] = list(map(str, range(1 + tab * 16, 17 + tab * 16)))
    for tab in range(3):
        replacements[457 + tab] = ["Ready", "Pressed"]
    replacements[DEFAULT] = notes
    for index in (*range(FOLLOW, FOLLOW+4), SAVE, LOAD):
        replacements[index] = ["Ready", "Pressed"]
    replacements[SLOT] = [f"{slot:02d}" for slot in range(1, 33)]
    replacements[STATUS] = ["Ready", "Pattern saved", "Pattern loaded", "Empty slot",
                            "Plugin drive unavailable", "Invalid pattern", "Storage error"]
    tabs = [page(i*16, i, output) for i in range(4)] + [patterns_page(output)]
    tui = {"pageData": {"version": 1, "componentDefinitions": {"version": 2, "importFiles": [],
                        "localComponentDefinitions": components}, "replacementStrings":
                        [{"key": handle(i), "value": values} for i, values in replacements.items()],
                        "info": INFO, "tabs": tabs}}
    knobs = {f"Q-Link {i}": -1 for i in range(1, 17)}
    qlinks = {"version": 4, "info": INFO, "Screen Mode Q-Links": {"version": 4, "map": [
              {"Tab": i+1, "SubTab": 1, "Bank Direction": "Column", "Q-Links": knobs} for i in range(len(tabs))]},
              "Program Mode Q-Links": knobs}
    for filename, content in (("TUI.json", tui), ("Q-Links.json", qlinks)):
        (output / filename).write_text(json.dumps(content, separators=(",", ":")) + "\n")


if __name__ == "__main__":
    build(Path(sys.argv[1]))
