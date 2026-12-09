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
MASTER = PATCH_SLOT + 1
OP_ENVELOPE = MASTER + 7
PITCH_ENVELOPE = OP_ENVELOPE + 6 * 7
EXCLUDE, PRESET = PITCH_ENVELOPE + 8, PITCH_ENVELOPE + 14
APPLY, KICK = PRESET + 6, PRESET + 12
MASTER_LABELS = ("Attack", "Length", "Punch", "Snap", "Body", "Texture", "Tail")
OP_ENVELOPE_LABELS = ("Attack", "Hold", "Transient Decay", "Knee Level", "Body Decay", "Sustain", "Release")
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


def fm_page(output, page, op=None):
    image = Image.new("RGB", (1280, 628), BACKGROUND)
    paint = ImageDraw.Draw(image)
    slots = []
    caption(paint, (110, 53), page if op is None else f"Operator {op + 1} / 6", 24)
    if op is None:
        caption(paint, (748, 53), "FM2 channel", 19)
        slots.append(entry("FM2 channel", "Value", {"version": 1, "handleName": "Data"},
                           "806 24 100 58", focus="Yes", binds=(("Data", handle(FM_CH)),)))
    slots.append(entry("Editor status", "Label", {"version": 1, "textStyle": style(24, argb(HIGHLIGHT)),
                      "type": "Value", "handleName": handle(STATUS)}, "928 24 328 58" if op is None else "994 24 270 58"))
    caption(paint, (87, 126) if op is None else (285, 53), "FM Out", 21)
    slots.append(entry("FM Out", "Value", {"version": 1, "handleName": "Data"}, "155 100 100 58" if op is None else "350 24 100 58",
                       focus="Yes", binds=(("Data", handle(SYSEX_OUT)),)))
    slots.append(voice_switch(output, "1018 100 228 53" if op is None else "756 25 228 53"))
    footer = ()
    if page == "Master":
        groups = [
            ("Transient", MASTER_LABELS[:4], range(MASTER, MASTER + 4)),
            ("Decay and release", MASTER_LABELS[4:], range(MASTER + 4, MASTER + 7)),
            ("Voice", ("Algorithm", "Feedback"), (ALGORITHM, ALGORITHM + 1)),
        ]
        footer = ("Positive Attack and Snap are faster. Positive Length, Body, Texture and Tail are longer.",
                  "Punch deepens the transient drop. Body targets carriers. Snap and Texture target modulators.")
    elif page == "Pitch Envelope":
        groups = [
            ("Pitch offset · st", ("Peak", "Bend target", "Held", "Start / return"), range(PITCH_ENVELOPE, PITCH_ENVELOPE + 4)),
            ("Timing · est. ms", ("Rise", "Bend time", "Settle", "Return time"), range(PITCH_ENVELOPE + 4, PITCH_ENVELOPE + 8)),
        ]
        slots.append(command(output, "Kick Drop", "kick-drop", KICK, 526, 221, 200, 58))
        caption(paint, (626, 301), "+6 st to zero", 18, MUTED)
        footer = ("Pitch starts at Start / Return and goes through Peak and Bend to Held.",
                  "On key-up it moves from the current pitch to Start / Return.")
    elif page == "Volca CC":
        groups = [
            ("Hardware envelopes", ("Mod attack", "Mod decay", "Carrier attack", "Carrier decay"), range(MACROS, MACROS + 4)),
            ("LFO and effects", ("LFO rate", "Pitch depth", "Chorus", "Reverb"), range(MACROS + 4, MACROS + 8)),
            ("Voice", ("Algorithm",), (ALGORITHM,)),
        ]
    else:
        start = FM_FIRST + op * OP_FIELDS
        tuning = ("Tuning", ("Output level", "Coarse tune", "Fine tune", "Detune"), range(start, start + 4))
        if page == "Raw":
            slots.append(command(output, "Zero OP Envelope", "zero-envelope", PATTERN_STATUS + 1 + op,
                                 475, 25, 252, 53))
            groups = [
                tuning,
                ("Envelope rate", ("R1  Attack", "R2  After attack", "R3  Into sustain", "R4  Release"), range(start + 4, start + 8)),
                ("Target level", ("L1  Attack end", "L2  Next level", "L3  Held level", "L4  Start / end"), range(start + 8, start + 12)),
                ("Operator / Voice", ("Osc. mode", "Operator on", "Algorithm", "Feedback"), (start + 12, start + 13, ALGORITHM, ALGORITHM + 1)),
            ]
            footer = ("R1 moves L4 → L1, R2 moves L1 → L2, R3 moves L2 → L3. Key-up uses R4 to return to L4.",)
        else:
            env = OP_ENVELOPE + op * 7
            groups = [
                tuning,
                ("Timing · est. ms", tuple(OP_ENVELOPE_LABELS[i] for i in (0, 1, 2, 4)), (env, env + 1, env + 2, env + 4)),
                ("Levels / release", tuple(OP_ENVELOPE_LABELS[i] for i in (3, 5, 6)) + ("Template",), (env + 3, env + 5, env + 6, PRESET + op)),
                ("Operator", ("Osc. mode", "Operator on", "Master edits"), (start + 12, start + 13, EXCLUDE + op)),
            ]
            slots.append(command(output, "Apply Template", "apply-envelope", APPLY + op, 750, 459, 220, 53))
            footer = ("Hold uses the transient stage when Knee matches the attack peak. Release is in estimated ms.",
                      "For the native rates and levels, cycle the Patterns tab to Raw 1–6.")

    qlinks = {f"Q-Link {i}": -1 for i in range(1, 17)}
    bounds = []
    heading_y, first_row, row_spacing = (187, 215, 83) if op is None else (139, 166, 92)
    for column, (heading, labels, indices) in enumerate(groups):
        x = 11 + column * 245
        caption(paint, (x + 115, heading_y), heading, 20)
        bounds.append(f"{x+119} {first_row-8} 122 {row_spacing * (len(labels) - 1) + 84}")
        for row, (label, index) in enumerate(zip(labels, indices)):
            y = first_row + row * row_spacing
            lines = ("Transient", "Decay") if label == "Transient Decay" else (label,)
            for j, line in enumerate(lines):
                caption(paint, (x + 61, y + 34 + (2 * j - len(lines) + 1) * 10), line, 16)
            slots.append(entry(label, "Envelope Value", {"version": 1, "handleName": "Data"},
                               f"{x+127} {y} 106 68", focus="Yes", binds=(("Data", handle(index)),)))
            qlinks[f"Q-Link {13+column-4*row}"] = index
    for i, line in enumerate(footer):
        caption(paint, (640, 556 + i * 27), line, 18, MUTED)

    diagram_y = 214 if op is None else 160
    for index in range(len(ALGORITHMS)):
        slots.append(image_widget(f"Algorithm {index+1} routing", f"routing-{index+1:02}.png",
                                  f"990 {diagram_y} {WIDTH} {HEIGHT}",
                                  invalid=(f"IndexedEnabling/{index}/32/{handle(ALGORITHM)}",)))
    filename = f"{page.lower().replace(' ', '-')}{'' if op is None else f'-{op + 1}'}.png"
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
    if op is None:
        key, sub, tab = 4, ("Master", "Pitch Envelope", "Volca CC").index(page), "Pitch EG" if page == "Pitch Envelope" else page
    elif page == "Raw":
        key, sub, tab = 6, op + 1, f"Raw {op + 1}"
    else:
        key, sub, tab = 5, op, f"OP {op + 1}"
    return {"version": 1, "tabName": tab, "fnKeyIndex": key, "fnKeySubIndex": sub,
            "componentDefinition": definition(slots), "qlinkBoundsData": bounds}, qlinks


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
    fm_value = value_slot("Envelope Value", 106, 68, text_size=22)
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
    times = ["—", *map(str, range(100))]
    for multiplier in (10, 100, 1000, 10000):
        times.extend(str(i * multiplier) for i in range(10, 100))
    signed = ["0" if i == 0 else f"{i:+d}" for i in range(-100, 101)]
    for i in range(7):
        replacements[MASTER + i] = signed
    for op in range(6):
        for i in range(7):
            replacements[OP_ENVELOPE + 7 * op + i] = percentages if i in (3, 5) else times
        replacements[EXCLUDE + op] = ["Include", "Exclude"]
        replacements[PRESET + op] = ["Choose", "Impulse", "Decay", "Dual Decay", "ADSR", "Swell", "Reverse"]
    for i in range(4, 8):
        replacements[PITCH_ENVELOPE + i] = times
    knobs = {f"Q-Link {i}": -1 for i in range(1, 17)}
    pages = [(page(i * 16, i, output), knobs) for i in range(4)]
    pages += [fm_page(output, tab) for tab in ("Master", "Pitch Envelope", "Volca CC")]
    pages += [fm_page(output, "Modern", i) for i in range(6)]
    pages.append((patterns_page(output), knobs))
    pages += [fm_page(output, "Raw", i) for i in range(6)]
    tabs, fm_maps = zip(*pages)
    tui = {"pageData": {"version": 1, "componentDefinitions": {"version": 2, "importFiles": [],
                        "localComponentDefinitions": components}, "replacementStrings":
                        [{"key": handle(i), "value": values} for i, values in replacements.items()],
                        "info": INFO, "tabs": tabs}}
    qlinks = {"version": 4, "info": INFO, "Screen Mode Q-Links": {"version": 4, "map": [
              {"Tab": tab["fnKeyIndex"]+1, "SubTab": tab["fnKeySubIndex"]+1, "Bank Direction": "Column", "Q-Links": mapping}
              for tab, mapping in zip(tabs, fm_maps)]},
              "Program Mode Q-Links": knobs}
    for filename, content in (("TUI.json", tui), ("Q-Links.json", qlinks)):
        (output / filename).write_text(json.dumps(content, separators=(",", ":")) + "\n")


if __name__ == "__main__":
    build(Path(sys.argv[1]))
