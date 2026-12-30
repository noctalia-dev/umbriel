#!/usr/bin/env bash
# harness: outputs=2
# harness: overrides=true
# Each request closes its socket. Only the compositor can roll back an abandoned preview.
set -euo pipefail

python3 - <<'PY'
import json
import os
from pathlib import Path
import select
import socket
import subprocess


def request(cmd, reject=False, **kwargs):
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(5)
        client.connect(os.environ["UMBRIEL_SOCKET"])
        client.sendall((json.dumps(dict(cmd=cmd, **kwargs)) + "\n").encode())
        reply = json.loads(client.makefile("rb").readline())
    assert ("err" if reject else "ok") in reply, (cmd, reply)
    return reply.get("ok")


def abandon_preview(changes):
    # Refuse the reply before sending. Wait for the server to close its end so the
    # next request observes the result even when the compositor is busy.
    with socket.socket(socket.AF_UNIX) as client:
        client.connect(os.environ["UMBRIEL_SOCKET"])
        client.shutdown(socket.SHUT_RD)
        client.sendall((json.dumps({"cmd": "output-preview", "set": changes}) + "\n").encode())
        closed = select.poll()
        closed.register(client, select.POLLHUP)
        assert closed.poll(5000), "preview connection did not close"


def depths():
    return {out["name"]: out["bit_depth"] for out in request("color")["outputs"]}


def layout():
    return {out["name"]: {k: out[k] for k in ("enabled", "position", "scale", "transform", "logical_size")}
            for out in request("outputs")}


def modes_applied():
    return Path(os.environ["UMBRIEL_LOG"]).read_text().count("applied mode=")


first, second = "HEADLESS-1", "HEADLESS-2"
scale = f"output.{first}.scale"
position = f"output.{second}.position"
transform = f"output.{first}.transform"
edit = {scale: 1.25, position: [-1280, 40], transform: "90"}
saved = Path(request("config-dump")["overrides_path"])
before = layout()
for invalid in ({"layout.gap": 30}, {"output.missing.enabled": True}, {scale: "oops"},
                {f"output.{name}.enabled": False for name in (first, second)}):
    request("output-preview", reject=True, set=invalid)
request("output-preview", reject=True, unset_all=True)
request("output-preview", reject=True, unset=["layout.gap"])
assert layout() == before and not saved.exists()

original_depths = depths()
abandon_preview({**edit, f"output.{first}.bit_depth": 10})
assert layout() == before and depths() == original_depths and not saved.exists(), layout()

request("config-set", args=[scale, "1.5"])
request("output-preview", reject=True, set=edit)
assert layout()[first]["scale"] == 1.5
request("config-unset", args=[scale])
request("config-set", args=["layout.gap", "13"])
preview = request("output-preview", set=edit)
assert preview["timeout_ms"] == 15000
changed = layout()
assert changed[first]["scale"] == 1.25 and changed[first]["transform"] == "90", changed
assert changed[second]["position"] == {"x": -1280, "y": 40}, changed
assert not saved.exists()
request("output-preview", reject=True, set=edit)
abandon_preview({scale: 2})
assert layout() == changed
manager = os.environ["UMBRIEL_OUTPUT_MANAGEMENT_CLIENT"]
competing = subprocess.run([manager, "apply", "disable", second], capture_output=True)
assert competing.returncode != 0
request("output-confirm", reject=True, id=preview["id"] + 1)
assert layout() == changed and not saved.exists()
request("output-revert", id=preview["id"])
assert layout() == before and not saved.exists(), layout()
request("output-confirm", reject=True, id=preview["id"])
assert layout() == before and not saved.exists(), layout()

current = request("output-preview", set={f"output.{first}.mode": "800x600@60"})
assert layout()[first]["logical_size"] == {"width": 800, "height": 600}
subprocess.run([os.environ["UMBRIEL"], "msg", "config-reload"], check=True)
request("output-confirm", reject=True, id=current["id"])
assert layout() == before and not saved.exists()

current = request("output-preview", set=edit)
request("output-revert", reject=True, id=preview["id"])
applied = modes_applied()
request("output-confirm", id=current["id"])
assert saved.exists() and layout() == changed
assert modes_applied() == applied, "confirming a preview configured the outputs again"
subprocess.run([os.environ["UMBRIEL"], "msg", "config-reload"], check=True)
assert layout() == changed
assert request("config-dump")["runtime_overrides"] == {"layout": {"gap": 13}}
original = saved.read_bytes()
reset = request("output-preview", unset=list(edit))
assert layout() == before and saved.read_bytes() == original, layout()
request("output-revert", id=reset["id"])
assert layout() == changed

# A disconnected monitor invalidates the preview, including its confirmation ID.
request("output-create", args=["preview-extra", "800x600"])
current = request("output-preview", set={scale: 2})
assert layout()[first]["scale"] == 2
request("output-destroy", args=["preview-extra"])
request("output-confirm", reject=True, id=current["id"])
assert layout() == changed and saved.read_bytes() == original

# A competing edit must survive a failed confirmation.
current = request("output-preview", set={scale: 2})
saved.write_bytes(original + b"\n[layout]\ngap = 16\n")
request("output-confirm", reject=True, id=current["id"])
assert layout() == changed and b"gap = 16" in saved.read_bytes()
subprocess.run([os.environ["UMBRIEL"], "msg", "config-reload"], check=True)
current = request("output-preview", unset=list(edit))
request("output-confirm", id=current["id"])
assert layout() == before
assert request("config-dump")["overrides"] == {"layout": {"gap": 16}}

# Rolling back a disabled automatic head restores its place in the automatic order.
original = saved.read_bytes()
left, right = sorted(before, key=lambda name: before[name]["position"]["x"])
disabled = request("output-preview", set={f"output.{left}.enabled": False})
assert not layout()[left]["enabled"]
request("output-revert", id=disabled["id"])
assert layout() == before and saved.read_bytes() == original, layout()
current = request("output-preview", set={f"output.{left}.scale": 2})
reflow = layout()
assert reflow[right]["position"]["x"] == reflow[left]["logical_size"]["width"]
request("output-revert", id=current["id"])
assert layout() == before

# Restore the live coordinates even when they came from a Wayland output-management client.
subprocess.run([manager, "apply", "enable", second, "1400", "120"], check=True)
manual = layout()
assert manual[second]["position"] == {"x": 1400, "y": 120}
current = request("output-preview", set={position: [-1280, 0]})
assert layout()[second]["position"]["x"] == -1280
request("output-revert", id=current["id"])
assert layout() == manual
PY
