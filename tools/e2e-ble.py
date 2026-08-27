#!/usr/bin/env python3
"""Hardware end-to-end test for the R8W Panel's BLE config service.

Run from any computer with a Bluetooth adapter (pip install bleak) while a
freshly power-cycled panel is in range — a never-claimed unit only
advertises for its first 60 s after power-on (or hold BOOT ~3 s for the
re-pairing window). The machine this runs on becomes/acts as the owner
phone, so expect the OS pairing prompt on first contact.

    python3 tools/e2e-ble.py            # full pass, restores what it changes
    python3 tools/e2e-ble.py --address AA:BB:...   # skip scanning

Exercises, over the real radio: discovery by service UUID, bonding via the
encrypted CMD-RX, every read command, a set= round-trip with persistence
readback, screen-set/preview/clear, alert preview on the physical matrix,
and the live event stream.
"""

import argparse
import asyncio
import json
import sys

try:
    from bleak import BleakClient, BleakScanner
except ImportError:
    sys.exit("pip install bleak")

SERVICE = "c0de0001-8f7a-4a2b-b1c9-2a58e1f0d8c3"
CMD_RX = "c0de0002-8f7a-4a2b-b1c9-2a58e1f0d8c3"
CMD_TX = "c0de0003-8f7a-4a2b-b1c9-2a58e1f0d8c3"
EVT = "c0de0004-8f7a-4a2b-b1c9-2a58e1f0d8c3"

PASS = 0
FAIL = 0


def check(name, condition, detail=""):
    global PASS, FAIL
    if condition:
        PASS += 1
        print(f"ok   {name}")
    else:
        FAIL += 1
        print(f"FAIL {name} {detail}")


class Panel:
    def __init__(self, client: BleakClient):
        self.client = client
        self.buffer = b""
        self.replies: dict[str, asyncio.Queue] = {}
        self.events = asyncio.Queue()

    def _on_notify(self, _handle, data: bytes):
        self.buffer += bytes(data)
        while b"\n" in self.buffer:
            line, self.buffer = self.buffer.split(b"\n", 1)
            text = line.decode(errors="replace").strip()
            if not text.startswith("r8w:"):
                continue
            key, _, body = text[4:].partition("=")
            try:
                doc = json.loads(body)
            except json.JSONDecodeError:
                continue
            if key == "evt":
                self.events.put_nowait(doc)
            else:
                self.replies.setdefault(key, asyncio.Queue()).put_nowait(doc)

    async def start(self):
        await self.client.start_notify(CMD_TX, self._on_notify)
        await self.client.start_notify(EVT, self._on_notify)

    async def request(self, command, reply_key, timeout=35.0):
        queue = self.replies.setdefault(reply_key, asyncio.Queue())
        err_queue = self.replies.setdefault("err", asyncio.Queue())
        while not queue.empty():
            queue.get_nowait()
        payload = f"r8w:{command}\n".encode()
        await self.client.write_gatt_char(CMD_RX, payload, response=False)
        get_reply = asyncio.create_task(queue.get())
        get_err = asyncio.create_task(err_queue.get())
        done, pending = await asyncio.wait(
            {get_reply, get_err},
            timeout=timeout,
            return_when=asyncio.FIRST_COMPLETED,
        )
        for task in pending:
            task.cancel()
        if not done:
            return None
        return done.pop().result()


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--address")
    args = parser.parse_args()

    address = args.address
    if not address:
        print("scanning for the panel (power-cycle it if this times out)…")
        device = await BleakScanner.find_device_by_filter(
            lambda d, ad: SERVICE in (ad.service_uuids or []),
            timeout=30.0,
        )
        if device is None:
            sys.exit("panel not found — is its claim/repair window open?")
        address = device.address
        print(f"found {device.name or '?'} at {address}")

    async with BleakClient(address, timeout=30.0) as client:
        panel = Panel(client)
        await panel.start()

        # Bonding happens on the first encrypted write; a rejected phone
        # (window closed, another owner) surfaces as a write/pairing error.
        pong = await panel.request("ping?", "pong", timeout=10.0)
        check("ping", pong is not None and pong.get("proto") == 2, str(pong))

        info = await panel.request("info?", "info")
        check("info", info is not None and "detector" in info, str(info))
        if info:
            print(f"     link={info['link']} detector={info['detector']}"
                  f" owner={info['owner']}")

        config = await panel.request("config?", "config")
        check("config", config is not None and "face_level" in config)
        original_level = config["face_level"] if config else 12

        panel_state = await panel.request("panel?", "panel")
        check("panel", panel_state is not None
              and len(panel_state.get("screens", [])) == 14)

        # set= round-trip + persistence readback.
        ack = await panel.request("set=face_level=200", "set-ack")
        check("set face_level", ack is not None and ack.get("ok")
              and ack.get("persisted"))
        config2 = await panel.request("config?", "config")
        check("set readback", config2 and config2["face_level"] == 200)
        bad = await panel.request("set=face_level=0", "set-ack")
        check("set bound rejected", bad is not None and "error" in bad)

        # Screen preview: the panel should visibly show a checkerboard.
        rows = "/".join(["#.#.#.#.#." if r % 2 == 0 else ".#.#.#.#.#"
                         for r in range(6)])
        ack = await panel.request(f"screen-preview=face_connected:00FF80:{rows}",
                                  "screen-ack")
        check("screen preview", ack is not None and ack.get("preview"))
        print("     >>> the panel should show a green checkerboard now <<<")
        await asyncio.sleep(3)
        await panel.request("screen-preview=clear", "screen-ack")

        # Persistent override + clear.
        ack = await panel.request(f"screen-set=face_connected:00FF80:{rows}",
                                  "screen-ack")
        check("screen set", ack is not None and ack.get("persisted"))
        ack = await panel.request("screen-clear=face_connected", "screen-ack")
        check("screen clear", ack is not None and ack.get("cleared"))

        # Alert preview on the matrix.
        ack = await panel.request("preview=ka:7:F", "preview-ack")
        check("alert preview", ack is not None and ack.get("ok"))
        print("     >>> the panel should flash a Ka/front alert now <<<")
        await asyncio.sleep(2)
        await panel.request("preview=clear", "preview-ack")

        # Live events.
        ack = await panel.request("events=on", "events-ack")
        check("events on", ack is not None and ack.get("events") is True)
        await panel.request("preview=k:4:0", "preview-ack")
        try:
            event = await asyncio.wait_for(panel.events.get(), timeout=5.0)
            check("event received", "t" in event, str(event))
        except asyncio.TimeoutError:
            check("event received", False, "no event within 5 s")
        await panel.request("preview=clear", "preview-ack")
        await panel.request("events=off", "events-ack")

        # Restore what we changed.
        await panel.request(f"set=face_level={original_level}", "set-ack")

    print(f"\n{PASS} passed, {FAIL} failed")
    sys.exit(1 if FAIL else 0)


if __name__ == "__main__":
    asyncio.run(main())
