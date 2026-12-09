import json
import re
from pathlib import Path
import sys

data = json.loads((Path(sys.argv[1]) / "TUI.json").read_bytes())["pageData"]
assert len(data["tabs"]) == 20
strings = {e["key"]: e["value"] for e in data["replacementStrings"]}
defs = {e["key"]: e["value"] for e in data["componentDefinitions"]["localComponentDefinitions"]}
for tab, page in enumerate(data["tabs"][:4]):
    children = page["componentDefinition"]["componentsData"]
    default = next(c for c in children if c["componentData"]["name"] == "Default pitch")
    assert default["handle remapping"]["map"][0]["value"] == "Parameter 560"
    assert default["bounds"]["acceptsHWFocus"] == "Yes"
    follow = next(c for c in children if c["componentData"]["name"] == "Use Default")
    assert follow["componentData"]["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {561+tab}"
    assert len([c for c in children if c["componentData"]["name"] == "Edit selected step"]) == 96
    buttons = [c for c in children if c["componentData"]["name"].startswith("Copy to Page ")]
    assert len(buttons) == (1 if tab < 3 else 0)
    if buttons:
        copy = buttons[0]["componentData"]
        assert copy["type"] == "Button" and copy["name"] == f"Copy to Page {tab+2}"
        assert copy["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {457+tab}"
        assert buttons[0]["bounds"]["acceptsHWFocus"] == "No"
        for image in ("offImage", "onImage"):
            assert (Path(sys.argv[1]) / copy["data"][image]).is_file()
    for cell in range(16):
        i = 16*tab + cell
        pitch = f"Parameter {5+2*i}"
        slot = next(c for c in children if c["componentData"]["type"] == f"Cell{i}")
        assert defs[f"Cell{i}"]["actions"][0]["handleName"] == f"Parameter {389+i}"
        assert slot["bounds"]["acceptsHWFocus"] == "Yes"
        assert slot["handle remapping"]["map"][0]["value"] == pitch
        assert len(strings[pitch]) == 128 and strings[pitch][60:62] == ["C3","C#3"]
        toggle = next(c for c in children if c["componentData"]["name"] == f"Enable {i+1}")
        assert toggle["componentData"]["data"]["handleName"] == f"Parameter {6+2*i}"
        editors = [c for c in children if c["componentData"]["name"] == "Edit selected step"
                   and c["bounds"]["additionalInvalidatingHandles"] == [f"IndexedEnabling/{cell}/16/Parameter {453+tab}"]]
        assert [c["handle remapping"]["map"][0]["value"] for c in editors] == [
            pitch, *[f"Parameter {133+4*i+j}" for j in range(4)], f"Parameter {578+i}"]
print("PASS  four pages, 64 pitch targets, independent toggles and all selected-step editor mappings")

qlinks = json.loads((Path(sys.argv[1]) / "Q-Links.json").read_bytes())
maps = qlinks["Screen Mode Q-Links"]["map"]
def widgets(page):
    return page["componentDefinition"]["componentsData"]

def bindings(page):
    return {c["componentData"]["name"]: int(c["handle remapping"]["map"][0]["value"].split()[-1])
            for c in widgets(page) if c["componentData"]["type"] == "Envelope Value"}

master, pitch, cc = data["tabs"][4:7]
assert [tab["tabName"] for tab in (master, pitch, cc)] == ["Master", "Pitch EG", "Volca CC"]
assert list(bindings(master).values()) == [*range(647, 654), 549, 550]
assert list(bindings(pitch).values()) == list(range(696, 704))
assert list(bindings(cc).values()) == [*range(551, 559), 549]
assert strings["Parameter 654"][:3] == ["—", "0", "1"]
assert len(strings["Parameter 654"]) == 461 and strings["Parameter 654"][-1] == "990000"
assert strings["Parameter 657"][-1] == "100%"
assert strings["Parameter 710"][1:] == ["Impulse", "Decay", "Dual Decay", "ADSR", "Swell", "Reverse"]
assert strings["Parameter 704"] == ["Include", "Exclude"]

for op, (modern, raw) in enumerate(zip(data["tabs"][7:13], data["tabs"][14:])):
    assert (modern["tabName"], modern["fnKeyIndex"], modern["fnKeySubIndex"]) == (f"OP {op+1}", 5, op)
    assert (raw["tabName"], raw["fnKeyIndex"], raw["fnKeySubIndex"]) == (f"Raw {op+1}", 6, op + 1)
    start = 465 + 14 * op
    env = 654 + 7 * op
    assert list(bindings(raw).values()) == [*range(start, start + 14), 549, 550]
    assert list(bindings(modern).values()) == [
        *range(start, start + 4), env, env + 1, env + 2, env + 4, env + 3, env + 5, env + 6,
        710 + op, start + 12, start + 13, 704 + op]
    reset, = [c for c in widgets(raw) if c["componentData"]["name"] == "Zero OP Envelope"]
    assert reset["componentData"]["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {569+op}"
    apply, = [c for c in widgets(modern) if c["componentData"]["name"] == "Apply Template"]
    assert apply["componentData"]["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {716+op}"

fm_pages = data["tabs"][4:13] + data["tabs"][14:]
for page in fm_pages:
    bank = next(m for m in maps if (m["Tab"], m["SubTab"]) == (page["fnKeyIndex"] + 1, page["fnKeySubIndex"] + 1))
    assert {v for v in bank["Q-Links"].values() if v >= 0} == set(bindings(page).values())
    for c in widgets(page):
        if c["componentData"]["type"] == "Envelope Value":
            x, y, w, h = map(int, c["bounds"]["bounds"].split())
            assert 0 <= x < x+w <= 1280 and 0 <= y < y+h <= 628 and h >= 68
            assert c["bounds"]["acceptsHWFocus"] == "Yes"
        assert c["componentData"]["type"] != "Envelope"
print("PASS  Master, Pitch EG, Volca CC and six operator pairs with isolated controls and Q-Link bindings")

for page in fm_pages:
    output = next(c for c in page["componentDefinition"]["componentsData"] if c["componentData"]["name"] == "FM Out")
    send, = [c for c in page["componentDefinition"]["componentsData"] if c["componentData"]["name"] == "Send Voice"]
    assert send["componentData"]["data"]["handleName"] == "Parameter 463"
    diagrams = [c for c in page["componentDefinition"]["componentsData"]
                if c["componentData"]["name"].endswith("routing")]
    assert len(diagrams) == 32
    for i, diagram in enumerate(diagrams):
        assert diagram["bounds"]["additionalInvalidatingHandles"] == [f"IndexedEnabling/{i}/32/Parameter 549", "IndexedEnabling/1/2/Parameter 577"]
        assert diagram["bounds"]["acceptsHWFocus"] == "No"
        assert diagram["componentData"]["data"]["image"] == f"routing-{i+1:02}.png"
        assert (Path(sys.argv[1]) / f"routing-{i+1:02}.png").is_file()
    assert output["handle remapping"]["map"][0]["value"] == "Parameter 559"
assert strings["Parameter 559"] == ["MPC A", "MPC B"]
print("PASS  physical SysEx jack selector on every Volca editor page")

patterns = data["tabs"][13]
assert (patterns["tabName"], patterns["fnKeyIndex"], patterns["fnKeySubIndex"]) == ("Patterns", 6, 0)
children = {c["componentData"]["name"]: c for c in patterns["componentDefinition"]["componentsData"]}
assert children["Pattern slot"]["handle remapping"]["map"][0]["value"] == "Parameter 565"
actions = {entry["componentData"]["data"]["handleName"]: entry["componentData"]["data"]
           for entry in patterns["componentDefinition"]["componentsData"]
           if entry["componentData"]["name"] in ("Save Pattern", "Load Pattern", "Save Patch", "Load Patch")}
assert set(actions) == {f"ResetOnGestureEnd/Parameter {i}" for i in (642, 643, 644, 645)}
for button in actions.values():
    assert (Path(sys.argv[1]) / button["offImage"]).is_file()
assert children["Send Voice"]["componentData"]["data"]["handleName"] == "Parameter 463"
assert children["Patch slot"]["handle remapping"]["map"][0]["value"] == "Parameter 646"
for name in ("Patch registry", "Patch slot", "Save Patch", "Load Patch", "Send Voice",
             "Industrial voice", "Load Voice"):
    assert children[name]["bounds"]["additionalInvalidatingHandles"] == ["IndexedEnabling/1/2/Parameter 577"]
for name in ("Pattern slot", "Save Pattern", "Load Pattern"):
    assert "additionalInvalidatingHandles" not in children[name]["bounds"]
assert children["Pattern status"]["componentData"]["data"]["handleName"] == "Parameter 568"
assert strings["Parameter 565"] == [f"{i:02d}" for i in range(1, 33)]
assert len(strings["Parameter 560"]) == 128 and strings["Parameter 560"][60] == "C3"
print("PASS  global pitch controls on every sequencer page and dedicated pattern slot, save, load, and status controls")

assert len(strings["Parameter 575"]) == 64
assert strings["Parameter 575"][18] == "19  SlowGrind3"
assert strings["Parameter 575"][31] == "32  Industrial"
assert strings["Parameter 575"][-1] == "User bank  32"
assert children["Industrial voice"]["handle remapping"]["map"][0]["value"] == "Parameter 575"
assert children["Load Voice"]["componentData"]["data"]["handleName"] == "ResetOnGestureEnd/Parameter 576"

assert strings["Parameter 578"] == ["Global", *[f"{i}%" for i in range(1, 101)]]
for page in data["tabs"][:4] + fm_pages:
    children = page["componentDefinition"]["componentsData"]
    toggle, = [c for c in children if c["componentData"]["name"] == "FM Editor"]
    assert toggle["componentData"]["data"]["handleName"] == "Parameter 577"

# Verify that the carriers identified by the voice macros agree with every routing diagram.
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from routing import ALGORITHMS
header = (Path(__file__).resolve().parents[1] / "src/envelopes.hpp").read_text()
masks = re.search(r"carrierMasks\[\] = \{(.*?)\};", header, re.S)[1]
assert [int(bitmask, 16) for bitmask in re.findall(r"0x[0-9a-f]+", masks)] == [
    sum(1 << (op - 1) for op in {int(chain[-1]) for chain in paths.split()})
    for paths, _ in ALGORITHMS
]
