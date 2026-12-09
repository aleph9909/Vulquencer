"""Build sequencer and FM2 touchscreen pages from fixed VST parameter indices."""
import json
import sys
from PIL import Image, ImageDraw, ImageFont
from pathlib import Path
from routing import ALGORITHMS, WIDTH, HEIGHT, build_routing

PITCH_FIRST = 5
MIDI_A, MIDI_B, FM_CH, SEND, STATUS, FM_FIRST = range(460, 466)
OP_FIELDS = 14
ALGORITHM = FM_FIRST + 6 * OP_FIELDS
MACROS = ALGORITHM + 2
SYSEX_OUT = MACROS + 8
DEFAULT_PITCH = SYSEX_OUT + 1
USE_DEFAULT = DEFAULT_PITCH + 1
SLOT, SAVE, LOAD, PATTERN_STATUS = range(USE_DEFAULT + 4, USE_DEFAULT + 8)
BANK_VOICE, LOAD_VOICE = PATTERN_STATUS + 7, PATTERN_STATUS + 8
INDUSTRIAL = (
    'Wvemachine', 'St.Machine', 'SIKMACHINE', 'Machinery',
    'MachineTom', 'MachineMan', 'MachineGun', 'Machine MS',
    'syn-steel', 'steelguit2', 'silvrClang', 'metalbrass',
    'hardsteel', '\\STEEL-DR.', 'WabblSteel', 'TharSHEblo',
    'THARSHEBL', 'TCH Harsh.', 'SlowGrind3', 'HiElGrind',
    'HarshDrive', 'XyloNoise', 'WhiteNoise', 'TINYNOISE',
    'Smash.X', 'Smash', 'Scld.Noise', 'MPNDG DOOM',
    '^Wobble.2^', 'WOBBLEBASS', 'MACHINES', 'Industrial',
)
FM_EDITOR, STEP_GATE = LOAD_VOICE + 1, LOAD_VOICE + 2
SAVE_MIDI, LOAD_MIDI, SAVE_PATCH, LOAD_PATCH, PATCH_SLOT = range(STEP_GATE + 64, STEP_GATE + 69)
PITCH_NAMES = tuple("C C# D D# E F F# G G# A A# B".split())
INFO = {"version": 1, "type": "CompleteDescription"}
BACKGROUND = "#110709"
PANEL = "#2a1015"
IDLE = "#38191d"
ACTIVE = "#801521"
ACCENT = "#f36c73"
HIGHLIGHT = "#ffb7b2"
TEXT = "#fff1ee"
MUTED = "#d9bebc"


def argb(colour):
    return "ff" + colour[1:]


def handle(index):
    return f"Parameter {index}"


def style(size, colour=argb(TEXT), justify="horizontallyCentred"):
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


def definition(children, background=argb(BACKGROUND)):
    colour = {"version": 1, "colour": background, "image": ""}
    return {"version": 2, "actions": [],
            "backgroundData": {"version": 1, "focussed": colour, "unfocussed": colour},
            "ignoreMousePresses": False, "disableCoarseDataWheel": True, "componentsData": children}


def focus_ring(rect):
    return entry("Focus", "Focus", {"version": 1, "backgroundColour": "00000000",
                 "outlineColour": argb(ACCENT), "backgroundInset": 2.0, "outlineThickness": 3.0},
                 rect, when="WhenFocussed")


def value_slot(name, width, height, offset=0, text_size=42):
    value = entry("Wheel value", "Knob", {"version": 4, "knobType": "ValueSlider",
                  "textStyle": style(text_size), "dragOrientation": "Vertical", "handleName": "Data"},
                  f"{offset} 0 {width - offset} {height}")
    return {"key": name, "value": definition([focus_ring(f"0 0 {width} {height}"), value], argb(PANEL))}


def font(size):
    return ImageFont.truetype("DejaVuSans-Bold.ttf", size)


def caption(draw, xy, text, size=24, colour=TEXT):
    draw.text(xy, text, fill=colour, font=font(size), anchor="mm")


def assets(output):
    # Text baked into the background and buttons stays visible on the original Live.
    for on in (False, True):
        image = Image.new("RGB", (77, 72), ACTIVE if on else IDLE)
        caption(ImageDraw.Draw(image), (38, 36), "ON" if on else "OFF", 22)
        image.save(output / ("on.png" if on else "off.png"))
    outline = Image.new("RGBA", (215, 72))
    ImageDraw.Draw(outline).rectangle((1, 1, 213, 70), outline=ACCENT, width=4)
    outline.save(output / "selected.png")
    Image.new("RGB", (292, 5), HIGHLIGHT).save(output / "play.png")


def command(output, label, stem, index, x, y, width, height):
    for state, colour in (("idle", IDLE), ("pressed", ACTIVE)):
        button = Image.new("RGB", (width, height), colour)
        ink = ImageDraw.Draw(button)
        ink.rectangle((1, 1, width - 2, height - 2), outline=ACCENT, width=2)
        caption(ink, (width // 2, height // 2), label)
        button.save(output / f"{stem}-{state}.png")
    data = {"version": 2, "onImage": f"{stem}-pressed.png", "offImage": f"{stem}-idle.png",
            "buttonId": 1, "numButtonsInGroup": 1, "handleName": f"ResetOnGestureEnd/{handle(index)}",
            "gestureBehaviour": "Instant"}
    return entry(label, "Button", data, f"{x} {y} {width} {height}")


def image_widget(name, filename, rect, **kwargs):
    data = {"version": 2, "imageType": "Regular", "colour": "0", "image": filename}
    return entry(name, "Image", data, rect, **kwargs)


def editor_switch(output, rect):
    for on in (False, True):
        image = Image.new("RGB", (204, 52), ACTIVE if on else IDLE)
        draw = ImageDraw.Draw(image)
        draw.rectangle((1, 1, 202, 50), outline=ACCENT, width=2)
        caption(draw, (102, 26), "FM Editor On" if on else "FM Editor Off", 21)
        image.save(output / ("editor-on.png" if on else "editor-off.png"))
    return entry("FM Editor", "Button",
                 {"version": 2, "onImage": "editor-on.png", "offImage": "editor-off.png",
                  "buttonId": 1, "numButtonsInGroup": 1, "handleName": handle(FM_EDITOR),
                  "gestureBehaviour": "Instant"}, rect)


def page(first, tab, output):
    page_img = Image.new("RGB", (1280, 628), BACKGROUND)
    paint = ImageDraw.Draw(page_img)
    select = handle(453 + tab)
    slots = []
    for title, label_x, x, idx in (("Sequence length", 114, 228, 1), ("Gate", 370, 417, 3),
                                    ("Default pitch", 623, 714, DEFAULT_PITCH)):
        caption(paint, (label_x, 41), title, 22)
        slots.append(entry(title, "Value", {"version": 1, "handleName": "Data"},
                           f"{x} 12 100 58", focus="Yes", binds=(("Data", handle(idx)),)))
    caption(paint, (883, 41), "Playing", 22)
    slots.append(entry("Playback position", "Label", {"version": 1, "textStyle": style(30, argb(HIGHLIGHT)),
                       "type": "Value", "handleName": handle(4)}, "937 10 150 60"))
    caption(paint, (1170, 41), f"Page {tab + 1} / 4", 25)
    slots.append(command(output, "Use Default", "use-default", USE_DEFAULT + tab, 193, 456, 193, 54))

    slots.append(editor_switch(output, "747 456 204 52"))

    if tab < 3:
        slots.append(command(output, f"Copy to Page {tab + 2}", f"copy-{tab + 2}",
                             457 + tab, 974, 456, 286, 54))

    for cell in range(16):
        step = first + cell
        pitch = PITCH_FIRST + step * 2
        x, y = 16 + cell % 4 * 316, 88 + cell // 4 * 94
        # A tap selects the cell and gives its pitch parameter hardware focus.
        # No button or label covers the cell's touch handler.
        body = definition([
            entry("Step number", "Label", {"version": 1, "textStyle": style(24, argb(MUTED)),
                  "type": "Text", "handleName": "Invalid", "text": f"{step + 1:02d}"}, "4 0 62 72"),
            entry("Pitch value", "Pitch display", {"version": 1, "handleName": "Data"}, "60 0 144 72"),
            image_widget("Selected outline", "selected.png", "0 0 215 72",
                         invalid=(f"IndexedEnabling/{cell}/16/{select}",))
        ], argb(PANEL))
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
        slots.append(entry("Selected step", "Label", {"version": 1, "textStyle": style(29, argb(HIGHLIGHT)),
                           "type": "Text", "handleName": "Invalid", "text": f"Step {step+1}"},
                           "16 465 160 49", invalid=show))
        for column, idx in enumerate([pitch, *range(133 + 4*step, 137 + 4*step), STEP_GATE + step]):
            slots.append(entry("Edit selected step", "Step Editor", {"version": 1, "handleName": "Data"},
                               f"{16 + 210*column} 547 198 68", focus="Yes",
                               binds=(("Data", handle(idx)),), invalid=show))
    for i, title in enumerate(("Pitch", "Velocity", "Trigger chance", "Octave up chance", "Octave down chance", "Note length")):
        caption(paint, (115+210*i, 526), title, 19)
    filename = f"page-{tab+1}.png"
    page_img.save(output / filename)
    root = definition(slots)
    for bg in ("focussed", "unfocussed"):
        root["backgroundData"][bg]["image"] = filename
    return {"version": 1, "tabName": f"{first+1}-{first+16}", "fnKeyIndex": tab, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": []}


def voice_switch(output, rect, **kwargs):
    for on in (False, True):
        button = Image.new("RGB", (228, 53), ACTIVE if on else IDLE)
        draw = ImageDraw.Draw(button)
        draw.rectangle((1, 1, 226, 51), outline=ACCENT, width=2)
        caption(draw, (114, 26), "Send Voice On" if on else "Send Voice Off", 20)
        button.save(output / ("voice-on.png" if on else "voice-off.png"))
    data = {"version": 2, "onImage": "voice-on.png", "offImage": "voice-off.png", "buttonId": 1,
            "numButtonsInGroup": 1, "handleName": handle(SEND), "gestureBehaviour": "Instant"}
    return entry("Send Voice", "Button", data, rect, **kwargs)


def fm_page(output, op=None):
    image = Image.new("RGB", (1280, 628), BACKGROUND)
    paint = ImageDraw.Draw(image)
    slots = []
    title = "Volca FM2" if op is None else f"Operator {op + 1} / 6"
    caption(paint, (110, 53), title, 24)
    routes = (("FM2 channel", 684, FM_CH),)
    for name, x, index in routes if op is None else ():
        caption(paint, (x+62, 53), name, 19)
        slots.append(entry(name, "Value", {"version": 1, "handleName": "Data"},
                           f"{x+122} 24 100 58", focus="Yes", binds=(("Data", handle(index)),)))
    slots.append(entry("Editor status", "Label", {"version": 1, "textStyle": style(24, argb(HIGHLIGHT)),
                      "type": "Value", "handleName": handle(STATUS)}, "928 24 328 58" if op is None else "994 24 270 58"))
    caption(paint, (87, 126) if op is None else (285, 53), "FM Out", 21)
    slots.append(entry("FM Out", "Value", {"version": 1, "handleName": "Data"}, "155 100 100 58" if op is None else "350 24 100 58",
                       focus="Yes", binds=(("Data", handle(SYSEX_OUT)),)))
    slots.append(voice_switch(output, "1018 100 228 53" if op is None else "756 25 228 53"))
    if op is None:
        caption(paint, (520, 126), "Send Voice loads the MPC voice for editing.", 20)
        groups = [
            ("Envelopes", ("Mod attack", "Mod decay", "Carrier attack", "Carrier decay"), range(MACROS, MACROS+4)),
            ("LFO and effects", ("LFO rate", "Pitch depth", "Chorus", "Reverb"), range(MACROS+4, MACROS+8)),
            ("Voice", ("Algorithm",), (ALGORITHM,)),
        ]
    else:
        slots.append(command(output, "Zero OP Envelope", "zero-envelope", PATTERN_STATUS + 1 + op,
                             475, 25, 252, 53))
        start = FM_FIRST + op * OP_FIELDS
        caption(paint, (640, 591), "Higher rate = faster. A carrier shapes volume. A modulator shapes tone.", 24, MUTED)
        groups = [
            ("Operator tuning", ("Output level", "Coarse tune", "Fine tune", "Detune"), range(start, start+4)),
            ("Envelope speed", ("R1  Attack", "R2  After attack", "R3  Into hold", "R4  Release"), range(start+4, start+8)),
            ("Target level", ("L1  Attack end", "L2  Next level", "L3  Held level", "L4  Start / end"), range(start+8, start+12)),
            ("Operator / Voice", ("Osc. mode", "Operator on", "Algorithm", "Feedback"), (start+12, start+13, ALGORITHM, ALGORITHM+1)),
        ]

    qlinks = {f"Q-Link {i}": -1 for i in range(1, 17)}
    bounds = []
    heading_y, first_row, row_spacing = (190, 224, 91) if op is None else (133, 174, 100)
    control_height = 68
    control = "FM Value" if op is None else "Operator Value"
    label_offset, value_offset, value_width = (82, 167, 124) if op is None else (65, 130, 96)
    for column, (heading, labels, indices) in enumerate(groups):
        x = (80 + column * 420) if op is None else (10 + column * 244)
        caption(paint, (x + (148 if op is None else 112), heading_y), heading, 25 if op is None else 19)
        bounds.append(f"{x+value_offset-8} {first_row-10} {value_width+16} {row_spacing * (len(labels) - 1) + control_height + 20}")
        for row, (label, index) in enumerate(zip(labels, indices)):
            y = first_row + row * row_spacing
            if op is not None and column in (1, 2):
                details = (("L4 → L1", "L1 → L2", "L2 → L3", "Key up → L4"),
                           ("First target", "Second target", "While held", "After release"))
                caption(paint, (x+label_offset, y+21), label, 16)
                caption(paint, (x+label_offset, y+48), details[column-1][row], 16, MUTED)
            else:
                caption(paint, (x+label_offset, y+control_height//2), label, 20 if op is None else 17)
            slots.append(entry(label, control, {"version": 1, "handleName": "Data"},
                               f"{x+value_offset} {y} {value_width} {control_height}", focus="Yes", binds=(("Data", handle(index)),)))
            qlinks[f"Q-Link {13+column-4*row}"] = index
    diagram_y = 303 if op is None else 160
    for index in range(len(ALGORITHMS)):
        slots.append(image_widget(f"Algorithm {index+1} routing", f"routing-{index+1:02}.png",
                                  f"990 {diagram_y} {WIDTH} {HEIGHT}",
                                  invalid=(f"IndexedEnabling/{index}/32/{handle(ALGORITHM)}",)))
    filename = "fm2.png" if op is None else f"operator-{op+1}.png"
    image.save(output / filename)
    enabled = f"IndexedEnabling/1/2/{handle(FM_EDITOR)}"
    for widget in slots:
        bounds_data = widget["bounds"]
        bounds_data["version"] = 2
        bounds_data["showWhenDataModelInvalid"] = "Hide"
        bounds_data.setdefault("additionalInvalidatingHandles", []).append(enabled)
    slots.insert(0, image_widget("FM editor background", filename, "0 0 1280 628", invalid=(enabled,)))
    slots.append(entry("Editor disabled", "Label", {"version": 1, "textStyle": style(30, argb(MUTED)),
                       "type": "Text", "handleName": "Invalid", "text": "FM Editor is off. The sequencer is still active."},
                       "165 583 950 42", invalid=(f"IndexedEnabling/0/2/{handle(FM_EDITOR)}",)))
    if op is None:
        for name, x, param in (("Note A", 228, MIDI_A), ("Note B", 454, MIDI_B)):
            slots.append(entry(name + " label", "Label", {"version": 1, "textStyle": style(22),
                               "type": "Text", "handleName": "Invalid", "text": name}, f"{x} 24 110 58"))
            slots.append(entry(name, "Value", {"version": 1, "handleName": "Data"},
                               f"{x+114} 24 100 58", focus="Yes", binds=(("Data", handle(param)),)))
    slots.append(editor_switch(output, "787 100 204 52" if op is None else "1058 99 204 52"))
    root = definition(slots)
    return {"version": 1, "tabName": "Volca" if op is None else f"OP {op+1}",
            "fnKeyIndex": 4 if op is None else 5, "fnKeySubIndex": 0 if op is None else op,
            "componentDefinition": root, "qlinkBoundsData": bounds}, qlinks


def patterns_page(output):
    image = Image.new("RGB", (1280, 628), BACKGROUND)
    paint = ImageDraw.Draw(image)
    caption(paint, (330, 114), "Patterns", 35)
    caption(paint, (236, 188), "Pattern slot", 22)
    enabled = (f"IndexedEnabling/1/2/{handle(FM_EDITOR)}",)
    patch_art = Image.new("RGB", (596, 524), BACKGROUND)
    patch_paint = ImageDraw.Draw(patch_art)
    patch_paint.line((4, 8, 4, 510), fill=IDLE, width=3)
    caption(patch_paint, (298, 54), "Patches", 35)
    caption(patch_paint, (204, 128), "Patch slot", 22)
    patch_paint.line((40, 286, 554, 286), fill=IDLE, width=3)
    caption(patch_paint, (298, 323), "DX7 voice library", 25)
    patch_art.save(output / "patch-registry.png")

    children = [
        editor_switch(output, "1056 7 204 52"),
        entry("Pattern slot", "Value", {"version": 1, "handleName": "Data"}, "324 159 100 58",
              focus="Yes", binds=(("Data", handle(SLOT)),)),
        command(output, "Save Pattern", "registry-pattern-save", SAVE_MIDI, 83, 245, 238, 68),
        command(output, "Load Pattern", "registry-pattern-load", LOAD_MIDI, 339, 245, 238, 68),
        entry("Pattern status", "Label", {"version": 1, "textStyle": style(22, argb(HIGHLIGHT)),
              "type": "Value", "handleName": handle(PATTERN_STATUS)}, "42 545 581 55"),
    ]
    patch_controls = [
        entry("Patch slot", "Value", {"version": 1, "handleName": "Data"}, "934 159 100 58",
              focus="Yes", binds=(("Data", handle(PATCH_SLOT)),)),
        command(output, "Save Patch", "registry-patch-save", SAVE_PATCH, 689, 245, 238, 68),
        command(output, "Load Patch", "registry-patch-load", LOAD_PATCH, 945, 245, 238, 68),
        voice_switch(output, "826 325 228 53"),
        entry("Industrial voice", "Bank selector", {"version": 1, "handleName": "Data"},
              "728 415 430 76", focus="Yes", binds=(("Data", handle(BANK_VOICE)),)),
        command(output, "Load Voice", "load-voice", LOAD_VOICE, 768, 505, 350, 76),
    ]
    children.append(image_widget("Patch registry", "patch-registry.png", "642 60 596 524", invalid=enabled))
    for widget in patch_controls:
        widget["bounds"].update(version=2, showWhenDataModelInvalid="Hide",
                                additionalInvalidatingHandles=list(enabled))
    children.extend(patch_controls)
    image.save(output / "patterns.png")
    root = definition(children)
    for bg in ("focussed", "unfocussed"):
        root["backgroundData"][bg]["image"] = "patterns.png"
    return {"version": 1, "tabName": "Patterns", "fnKeyIndex": 6, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": []}


components = []


def build(output):
    output.mkdir(parents=True, exist_ok=True)
    components[:] = [value_slot("Value", 100, 58), value_slot("Step Editor", 198, 68),
                     value_slot("Bank selector", 430, 76, text_size=36)]
    pitch_display = value_slot("Pitch display", 144, 72)
    pitch_display["value"]["ignoreMousePresses"] = True
    components.append(pitch_display)
    for name, width in (("FM Value", 124), ("Operator Value", 96)):
        fm_value = value_slot(name, width, 68, text_size=38)
        fm_value["value"]["actions"] = [{"version": 1, "onAction": "Mouse Down", "handler": "Q-Link",
                                        "handleName": "Data", "additionalData": ""}]
        components.append(fm_value)
    build_routing(output, caption)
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
    channels = list(map(str, range(1, 17)))
    replacements.update({MIDI_A: channels, MIDI_B: ["Off", *channels], FM_CH: channels,
                         SEND: ["Off", "On"], SYSEX_OUT: ["MPC A", "MPC B"],
                         STATUS: ["Local voice", "Sending voice...", "Voice sent", "CC sent", "MIDI unavailable", "Send failed", "FM jack missing"],
                         ALGORITHM: list(map(str, range(1, 33))), ALGORITHM+1: list(map(str, range(8)))})
    replacements.update({DEFAULT_PITCH: notes, SLOT: [f"{i:02d}" for i in range(1, 33)],
                         PATCH_SLOT: [f"{i:02d}" for i in range(1, 33)],
                         PATTERN_STATUS: ["Ready", "Slot saved", "Slot loaded",
                                          "Slot is empty", "Plugin drive unavailable", "Invalid pattern file",
                                          "Could not read or write file", "Add FM-1_industrial.syx to Vulquencer Patterns", "Voice loaded",
                                          "Add User.syx to Vulquencer Patterns"]})
    replacements[BANK_VOICE] = [f"{i:02d}  {name}" for i, name in enumerate(INDUSTRIAL, 1)]
    replacements[BANK_VOICE] += [f"User bank  {i:02d}" for i in range(1, 33)]
    op_values = [range(100), range(32), range(100), range(-7, 8),
                 *([range(100)] * 8), ("Ratio", "Fixed"), ("Off", "On")]
    for op in range(6):
        for index, values in enumerate(op_values):
            replacements[FM_FIRST + op * OP_FIELDS + index] = list(map(str, values))
    for index in range(8):
        values = [-63, *range(-63, 64)] if index < 4 else range(128)
        if index in (4, 5):
            values = [raw * 100 // 128 for raw in range(128)]
        replacements[MACROS + index] = list(map(str, values))
    replacements[FM_EDITOR] = ["Off", "On"]
    for step in range(64):
        replacements[STEP_GATE + step] = ["Global", *percentages[1:]]
    tabs = [page(i*16, i, output) for i in range(4)]
    fm_tabs, fm_maps = zip(fm_page(output), *(fm_page(output, i) for i in range(6)))
    tabs.extend(fm_tabs)
    tabs.append(patterns_page(output))
    tui = {"pageData": {"version": 1, "componentDefinitions": {"version": 2, "importFiles": [],
                        "localComponentDefinitions": components}, "replacementStrings":
                        [{"key": handle(i), "value": values} for i, values in replacements.items()],
                        "info": INFO, "tabs": tabs}}
    knobs = {f"Q-Link {i}": -1 for i in range(1, 17)}
    qlinks = {"version": 4, "info": INFO, "Screen Mode Q-Links": {"version": 4, "map": [
              {"Tab": tab["fnKeyIndex"]+1, "SubTab": tab["fnKeySubIndex"]+1, "Bank Direction": "Column", "Q-Links": mapping}
              for tab, mapping in zip(tabs, [knobs]*4 + list(fm_maps) + [knobs])]},
              "Program Mode Q-Links": knobs}
    for filename, content in (("TUI.json", tui), ("Q-Links.json", qlinks)):
        (output / filename).write_text(json.dumps(content, separators=(",", ":")) + "\n")


if __name__ == "__main__":
    build(Path(sys.argv[1]))
