import json
from pathlib import Path
import sys

data = json.loads((Path(sys.argv[1]) / "TUI.json").read_bytes())["pageData"]
assert len(data["tabs"]) == 12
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
assert data["tabs"][4]["tabName"] == "Volca"
assert sorted(v for v in maps[4]["Q-Links"].values() if v >= 0) == [549, *range(551, 559)]
assert maps[4]["Q-Links"]["Q-Link 15"] == 549
unique = set()
for op, page in enumerate(data["tabs"][5:11]):
    assert page["tabName"] == f"OP {op+1}" and page["fnKeyIndex"] == 5 and page["fnKeySubIndex"] == op
    bank = maps[op + 5]
    assert bank["Tab"] == 6 and bank["SubTab"] == op+1
    op_first = 465 + 14*op
    expected = list(range(op_first, op_first+14))
    assert [bank["Q-Links"][f"Q-Link {i}"] for i in (13, 9, 5, 1)] == expected[:4]
    widgets = page["componentDefinition"]["componentsData"]
    reset, = [c for c in widgets if c["componentData"]["name"] == "Zero OP Envelope"]
    assert reset["componentData"]["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {569 + op}"
    controls = [c for c in widgets if c["componentData"]["type"] == "Operator Value"]
    assert [c["handle remapping"]["map"][0]["value"] for c in controls] == [f"Parameter {i}" for i in [*expected, 549, 550]]
    for column, fields in enumerate([expected[:4], expected[4:8], expected[8:12], [*expected[12:], 549, 550]]):
        for row, index in enumerate(fields):
            assert bank["Q-Links"][f"Q-Link {13 + column - 4*row}"] == index
    assert sorted(v for v in bank["Q-Links"].values() if v >= 0) == [*expected, 549, 550]
    assert all(c["componentData"]["type"] != "Envelope" for c in widgets)
    assert [c["componentData"]["name"] for c in controls[4:12]] == [
        "R1  Attack", "R2  After attack", "R3  Into hold", "R4  Release",
        "L1  Attack end", "L2  Next level", "L3  Held level", "L4  Start / end"]
    for c in controls:
        x, y, w, h = map(int, c["bounds"]["bounds"].split())
        assert 0 <= x < x+w <= 1280 and 0 <= y < y+h <= 628 and h >= 68
        assert c["bounds"]["acceptsHWFocus"] == "Yes"
    assert not unique.intersection(expected)
    unique.update(expected)
print("PASS  Volca CC page and six graph-free operator pages, labeled stage controls and Q-Link assignments")

for page in data["tabs"][4:11]:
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

patterns = data["tabs"][11]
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
for page in data["tabs"][:11]:
    children = page["componentDefinition"]["componentsData"]
    toggle, = [c for c in children if c["componentData"]["name"] == "FM Editor"]
    assert toggle["componentData"]["data"]["handleName"] == "Parameter 577"
