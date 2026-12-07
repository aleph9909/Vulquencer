import json
from pathlib import Path
import sys

data = json.loads((Path(sys.argv[1]) / "TUI.json").read_bytes())["pageData"]
assert len(data["tabs"]) == 5
strings = {e["key"]: e["value"] for e in data["replacementStrings"]}
defs = {e["key"]: e["value"] for e in data["componentDefinitions"]["localComponentDefinitions"]}
for tab, page in enumerate(data["tabs"][:4]):
    children = page["componentDefinition"]["componentsData"]
    assert len([c for c in children if c["componentData"]["name"] == "Edit selected step"]) == 80
    buttons = [c for c in children if c["componentData"]["name"].startswith("Copy to Page ")]
    assert len(buttons) == (1 if tab < 3 else 0)
    if buttons:
        copy = buttons[0]["componentData"]
        assert copy["type"] == "Button" and copy["name"] == f"Copy to Page {tab+2}"
        assert copy["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {457+tab}"
        assert buttons[0]["bounds"]["acceptsHWFocus"] == "No"
        for image in ("offImage", "onImage"):
            assert (Path(sys.argv[1]) / copy["data"][image]).is_file()
    root = next(c for c in children if c["componentData"]["name"] == "Default pitch")
    assert root["handle remapping"]["map"][0]["value"] == "Parameter 460"
    follow = next(c for c in children if c["componentData"]["name"] == "Use Default")
    assert follow["componentData"]["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {461+tab}"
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
            pitch, *[f"Parameter {133+4*i+j}" for j in range(4)]]
print("PASS  four pages, 64 pitch targets, independent toggles and all selected-step editor mappings")

patterns = data["tabs"][4]
assert patterns["tabName"] == "Patterns"
widgets = {c["componentData"]["name"]: c for c in patterns["componentDefinition"]["componentsData"]}
assert widgets["Pattern slot"]["handle remapping"]["map"][0]["value"] == "Parameter 465"
for index, name in enumerate(("Save Pattern", "Load Pattern"), 466):
    assert widgets[name]["componentData"]["data"]["handleName"] == f"ResetOnGestureEnd/Parameter {index}"
print("PASS  Default pitch, Use Default, and file save/load skin bindings")
