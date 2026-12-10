#!/usr/bin/env python3
"""
FROST Aqua configuration and test tool.

Talks to the FROST Aqua reminder firmware (schema frost-aqua-reminders/1) over
Bluetooth LE or over the USB serial console, using the same newline-terminated
JSON protocol as the app.

Install:   python -m pip install bleak pyserial
Run:       python aqua_tool.py              (menu, scans for BLE devices)
           python aqua_tool.py --serial COM8
           python aqua_tool.py --ble "FROST Aqua-1A2B"
           python aqua_tool.py --serial COM8 --test     (run the automatic test and exit)
"""

import argparse
import asyncio
import json
import sys
import time
from datetime import datetime

SVC_UUID = "f7a0a001-6c1e-4f0a-9b1e-a9ad0c0a0001"
RX_UUID = "f7a0a002-6c1e-4f0a-9b1e-a9ad0c0a0001"   # write: tool -> device
TX_UUID = "f7a0a003-6c1e-4f0a-9b1e-a9ad0c0a0001"   # notify: device -> tool
SCHEMA = "frost-aqua-reminders/1"
SOUNDS = ["none", "chime", "bubble", "beep", "melody", "robot", "alarm", "happy", "startup"]
REMINDERS = {"drink": "Drink water (drop LED)", "clean": "Clean bottle (bottle LED)", "bell": "Custom reminder (bell LED)"}

C = {"g": "\033[32m", "y": "\033[33m", "r": "\033[31m", "c": "\033[36m", "d": "\033[2m", "b": "\033[1m", "x": "\033[0m"}
STATE_COL = {"green": C["g"], "yellow": C["y"], "red": C["r"], "off": C["d"], "disabled": C["d"]}

if sys.platform == "win32":
    import os
    os.system("")  # enable ANSI colours in the Windows console


# ------------------------------------------------------------------ transports
class Transport:
    """Base: collects complete JSON lines from the device into a queue."""

    def __init__(self):
        self.lines = asyncio.Queue()
        self.buf = ""
        self.listeners = []          # callbacks for every received message
        self.loop = None

    def feed(self, text):
        self.buf += text
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            line = line.strip()
            if line:
                self.loop.call_soon_threadsafe(self._push, line)

    def _push(self, line):
        msg = None
        if line.startswith("{"):
            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                pass
        for cb in self.listeners:
            cb(line, msg)
        if msg is not None:
            self.lines.put_nowait(msg)

    async def send(self, obj):
        raise NotImplementedError

    async def close(self):
        pass


class SerialTransport(Transport):
    def __init__(self, port, baud=115200):
        super().__init__()
        self.port, self.baud = port, baud
        self.ser = None

    async def open(self):
        import serial
        import threading
        self.loop = asyncio.get_running_loop()
        self.ser = serial.Serial(self.port, self.baud, timeout=0.1)
        self.running = True

        def reader():
            while self.running:
                try:
                    data = self.ser.read(512)
                except Exception:
                    break
                if data:
                    self.feed(data.decode("utf-8", "replace").replace("\r", ""))
        threading.Thread(target=reader, daemon=True).start()
        return f"serial {self.port}"

    async def send(self, obj):
        data = (json.dumps(obj, separators=(",", ":")) + "\n").encode()
        await asyncio.get_running_loop().run_in_executor(None, self.ser.write, data)

    async def close(self):
        self.running = False
        if self.ser:
            self.ser.close()


class BleTransport(Transport):
    def __init__(self, target=None):
        super().__init__()
        self.target = target
        self.client = None

    @staticmethod
    async def scan(timeout=6.0):
        from bleak import BleakScanner
        found = await BleakScanner.discover(timeout=timeout, return_adv=True)
        out = []
        for dev, adv in found.values():
            name = adv.local_name or dev.name or ""
            if name.startswith("FROST Aqua") or SVC_UUID in [u.lower() for u in adv.service_uuids]:
                out.append((dev, name, adv.rssi))
        return sorted(out, key=lambda t: -t[2])

    async def open(self):
        from bleak import BleakClient, BleakScanner
        self.loop = asyncio.get_running_loop()
        dev = None
        if self.target and not self.target.startswith("FROST"):
            dev = self.target                      # MAC address / device id
        else:
            for d, name, rssi in await self.scan():
                if not self.target or name == self.target:
                    dev = d
                    break
        if dev is None:
            raise RuntimeError("No FROST Aqua found. Check it is powered and not connected to another phone.")
        self.client = BleakClient(dev)
        await self.client.connect()
        await self.client.start_notify(TX_UUID, lambda _h, data: self.feed(bytes(data).decode("utf-8", "replace")))
        name = getattr(dev, "name", None) or str(dev)
        return f"BLE {name}"

    async def send(self, obj):
        data = (json.dumps(obj, separators=(",", ":")) + "\n").encode()
        size = max(20, (self.client.mtu_size or 23) - 3)
        for i in range(0, len(data), size):
            await self.client.write_gatt_char(RX_UUID, data[i:i + size], response=True)

    async def close(self):
        if self.client and self.client.is_connected:
            await self.client.disconnect()


# ------------------------------------------------------------------ device API
class Aqua:
    def __init__(self, t: Transport):
        self.t = t
        self.verbose = False
        self._lock = None
        t.listeners.append(self._log)

    def _log(self, line, msg):
        if self.verbose or msg is None:
            print(f"{C['d']}  << {line}{C['x']}")

    async def drain(self):
        while not self.t.lines.empty():
            self.t.lines.get_nowait()

    async def request(self, obj, want, timeout=4.0):
        """Send obj and wait for a reply that satisfies want(msg).
        Requests are serialised so two callers never steal each other's reply."""
        if self._lock is None:
            self._lock = asyncio.Lock()
        async with self._lock:
            return await self._request(obj, want, timeout)

    async def _request(self, obj, want, timeout):
        await self.drain()
        if self.verbose:
            print(f"{C['d']}  >> {json.dumps(obj)}{C['x']}")
        await self.t.send(obj)
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0:
                raise TimeoutError(f"no reply to {obj}")
            msg = await asyncio.wait_for(self.t.lines.get(), left)
            if want(msg):
                return msg

    async def status(self):
        return await self.request({"cmd": "get_status"}, lambda m: m.get("schema") == "frost-aqua-status/1")

    async def config(self):
        return await self.request({"cmd": "get_config"}, lambda m: m.get("schema") == SCHEMA and "reminders" in m)

    async def apply(self, cfg):
        cfg = dict(cfg)
        cfg.setdefault("schema", SCHEMA)
        r = await self.request(cfg, lambda m: "ok" in m)
        if not r["ok"]:
            raise RuntimeError(r.get("error", "rejected"))
        return r

    async def set_time(self):
        now = int(time.time())
        tz = int(datetime.now().astimezone().utcoffset().total_seconds() // 60)
        return await self.request({"cmd": "set_time", "time": now, "tz_offset_min": tz}, lambda m: "ok" in m)

    async def trigger(self, rid):
        return await self.request({"cmd": "trigger", "id": rid}, lambda m: m.get("schema") == "frost-aqua-status/1" or "ok" in m)

    async def ack(self, rid=None):
        cmd = {"cmd": "ack", "id": rid} if rid else {"cmd": "ack"}
        return await self.request(cmd, lambda m: m.get("schema") == "frost-aqua-status/1" or m.get("ok") is False)

    async def identify(self, led):
        return await self.request({"cmd": "identify", "led": led}, lambda m: "ok" in m)

    async def goal_reset(self):
        return await self.request({"cmd": "goal_reset"}, lambda m: "ok" in m)

    async def celebrate(self):
        return await self.request({"cmd": "celebrate"}, lambda m: "ok" in m)

    async def play(self, sound, volume=None):
        cmd = {"cmd": "play", "sound": sound}
        if volume is not None:
            cmd["volume"] = volume
        r = await self.request(cmd, lambda m: "ok" in m)
        if not r["ok"]:
            raise RuntimeError(r.get("error", "rejected"))
        return r

    async def factory_reset(self):
        return await self.request({"cmd": "factory_reset"}, lambda m: "ok" in m)


# ------------------------------------------------------------------ display
def show_status(s):
    clock = datetime.fromtimestamp(s["time"]).strftime("%H:%M:%S") if s.get("clock_set") else "not set"
    print(f"\n{C['b']}FROST Aqua{C['x']}  fw {s.get('fw')}  up {s.get('uptime_s')} s  clock {clock}  "
          f"bottle {'present' if s.get('bottle_present') else 'lifted'}")
    for r in s.get("reminders", []):
        st = r["state"]
        extra = f"active {r['active_s']} s" if "active_s" in r else (f"next in {r['next_in_s']} s" if "next_in_s" in r else "")
        print(f"  {r['id']:<6} {STATE_COL.get(st, '')}{st:<9}{C['x']} {extra:<18} acks {r['acks']}  reached red {r['reached_red']}  last ack after {r['last_ack_s']} s")
    gl = s.get("goal")
    if gl:
        print(f"  goal   {gl['today']} of {gl['target']} drinks today" + (f"  {C['y']}TROPHY{C['x']}" if gl["reached"] else ""))


def show_config(c):
    print(f"\n{C['b']}Config{C['x']}  brightness {c['brightness']}  colours {c['colors']}  tz {c['tz_offset_min']} min")
    print(f"  ack: edge {c['ack']['edge']}, sensor LOW = present: {c['ack']['ir_active_low']}, "
          f"debounce {c['ack']['debounce_ms']} ms, clears {c['ack']['clears']}")
    if c.get("led_map"):
        names = ["drop", "bell", "bottle", "trophy"]
        print("  LED order on the chain: " + ", ".join(f"{n} = {p + 1}" for n, p in zip(names, c["led_map"])))
    if c.get("goal"):
        gl, dk, cl = c["goal"], c["dock"], c["clean"]
        print(f"  goal: {'on' if gl['enabled'] else 'off'}, {gl['count']} drinks a day, rainbow for {gl['celebrate_s']} s on LED {gl['led']}")
        print(f"  dock LED: {'on' if dk['enabled'] else 'off'}, docked {dk['present']}, lifted {dk['lifted']}, at {dk['level_pct']}%")
        print(f"  clean: blinks {cl['color']}, done when the bottle is off the dock {cl['off_dock_s']} s")
    sd = c.get("sound")
    if sd:
        q = f"{sd['quiet']['start']}-{sd['quiet']['end']}" if sd.get("quiet") else "none"
        print(f"  sound: {'on' if sd['enabled'] else 'off'}, volume {sd['volume']}%, quiet hours {q}, "
              f"repeat while red every {sd['red_repeat_min']} min, ack chirp {'on' if sd['ack_sound'] else 'off'}")
    for r in c["reminders"]:
        sched = f"every {r.get('interval_min')} min" if r["mode"] == "interval" else "daily at " + ", ".join(r.get("times", []))
        win = f", window {r['window']['start']}-{r['window']['end']}" if r.get("window") else ""
        print(f"  {r['id']:<6} {'on ' if r['enabled'] else 'off'} LED {r['led']}  '{r['label']}'  {sched}{win}  "
              f"yellow after {r['yellow_after_min']} min, red after {r['red_after_min']} min"
              + (f", sound {r['sound']}" if "sound" in r else ""))


# ------------------------------------------------------------------ input helpers
async def ask(prompt, default=None):
    p = f"{prompt} [{default}]: " if default is not None else f"{prompt}: "
    v = (await asyncio.get_running_loop().run_in_executor(None, input, p)).strip()
    return v if v else ("" if default is None else str(default))


async def ask_int(prompt, default, lo=None, hi=None):
    while True:
        v = await ask(prompt, default)
        try:
            n = int(v)
            if (lo is None or n >= lo) and (hi is None or n <= hi):
                return n
        except ValueError:
            pass
        print(f"  Enter a whole number{f' from {lo}' if lo is not None else ''}{f' to {hi}' if hi is not None else ''}.")


async def ask_yes(prompt, default=True):
    v = (await ask(prompt + " (y/n)", "y" if default else "n")).lower()
    return v.startswith("y")


def valid_hhmm(s):
    try:
        datetime.strptime(s, "%H:%M")
        return len(s) == 5
    except ValueError:
        return False


async def ask_times(prompt, default):
    while True:
        v = await ask(prompt + " (HH:MM, comma separated)", ",".join(default))
        times = [t.strip() for t in v.split(",") if t.strip()]
        if times and all(valid_hhmm(t) for t in times) and len(times) <= 8:
            return times
        print("  Use 24-hour HH:MM, for example 09:00,21:30 (up to 8 times).")


# ------------------------------------------------------------------ menus
async def edit_reminder(dev, rid):
    cfg = await dev.config()
    r = next(x for x in cfg["reminders"] if x["id"] == rid)
    print(f"\n{C['b']}{REMINDERS[rid]}{C['x']}  (Enter keeps the current value)")
    new = {"id": rid}
    new["enabled"] = await ask_yes("Enabled", r["enabled"])
    new["label"] = (await ask("Label", r["label"]))[:23]
    mode = (await ask("Mode: interval or daily", r["mode"])).lower()
    new["mode"] = "interval" if mode.startswith("i") else "daily"
    if new["mode"] == "interval":
        new["interval_min"] = await ask_int("Repeat every (minutes)", r.get("interval_min") or 45, 1, 10080)
        w = r.get("window") or {}
        if await ask_yes("Only between set hours", bool(w)):
            s = await ask("  From (HH:MM)", w.get("start", "08:00"))
            e = await ask("  To (HH:MM)", w.get("end", "20:00"))
            if valid_hhmm(s) and valid_hhmm(e):
                new["window"] = {"start": s, "end": e}
            else:
                print("  Times not valid, window left unchanged.")
        else:
            new["window"] = False
    else:
        new["times"] = await ask_times("Times", r.get("times") or ["09:00"])
    new["yellow_after_min"] = await ask_int("Turn yellow after (minutes)", r["yellow_after_min"], 0)
    new["red_after_min"] = await ask_int("Turn red after (minutes)", max(r["red_after_min"], new["yellow_after_min"]), new["yellow_after_min"])
    new["led"] = await ask_int("LED index (0 drop, 1 bell, 2 bottle, 3 trophy)", r["led"], 0, 3)
    if "sound" in r:
        snd = (await ask(f"Sound ({', '.join(SOUNDS)})", r["sound"])).lower()
        new["sound"] = snd if snd in SOUNDS else r["sound"]
    await dev.apply({"reminders": [new]})
    print(f"{C['g']}Saved.{C['x']}")


async def edit_general(dev):
    cfg = await dev.config()
    print(f"\n{C['b']}LEDs and acknowledge{C['x']}  (Enter keeps the current value)")
    out = {"brightness": await ask_int("Brightness 0-255", cfg["brightness"], 0, 255), "colors": {}}
    for k in ("green", "yellow", "red"):
        v = await ask(f"{k.capitalize()} colour #RRGGBB", cfg["colors"][k])
        if len(v) == 7 and v.startswith("#"):
            out["colors"][k] = v.upper()
    a = cfg["ack"]
    edge = (await ask("Acknowledge on: lift, place or any", a["edge"])).lower()
    clears = (await ask("One acknowledge clears: all or oldest", a["clears"])).lower()
    out["ack"] = {
        "edge": edge if edge in ("lift", "place", "any") else a["edge"],
        "ir_active_low": await ask_yes("IR output is LOW when the bottle is present", a["ir_active_low"]),
        "debounce_ms": await ask_int("Debounce (ms)", a["debounce_ms"], 10, 2000),
        "clears": clears if clears in ("all", "oldest") else a["clears"],
    }
    await dev.apply(out)
    print(f"{C['g']}Saved.{C['x']}")


async def edit_sound(dev):
    cfg = await dev.config()
    sd = cfg.get("sound")
    if not sd:
        print(f"{C['r']}This firmware has no sound support (needs 0.2.0 or later).{C['x']}"); return
    print(f"\n{C['b']}Sound{C['x']}  (Enter keeps the current value)")
    out = {"enabled": await ask_yes("Sound on", sd["enabled"]),
           "volume": await ask_int("Volume 0-100", sd["volume"], 0, 100)}
    q = sd.get("quiet") or {}
    if await ask_yes("Quiet hours (no sound)", bool(q)):
        a = await ask("  From (HH:MM)", q.get("start", "22:00"))
        b = await ask("  To (HH:MM)", q.get("end", "07:00"))
        if valid_hhmm(a) and valid_hhmm(b):
            out["quiet"] = {"start": a, "end": b}
        else:
            print("  Times not valid, quiet hours left unchanged.")
    else:
        out["quiet"] = False
    out["red_repeat_min"] = await ask_int("While red, play again every N minutes (0 = once)", sd["red_repeat_min"], 0, 1440)
    out["ack_sound"] = await ask_yes("Happy chirp on acknowledge", sd["ack_sound"])
    await dev.apply({"sound": out})
    print(f"{C['g']}Saved.{C['x']}")


async def edit_goal(dev):
    cfg = await dev.config()
    if "goal" not in cfg:
        print(f"{C['r']}This firmware has no goal/dock support (needs 0.3.0 or later).{C['x']}"); return
    gl, dk, cl = cfg["goal"], cfg["dock"], cfg["clean"]
    print(f"\n{C['b']}Daily goal, dock LED and clean reminder{C['x']}  (Enter keeps the current value)")
    out = {"goal": {"enabled": await ask_yes("Trophy for a daily drink goal", gl["enabled"]),
                    "count": await ask_int("Drinks (acknowledged reminders) per day", gl["count"], 1, 50),
                    "celebrate_s": await ask_int("Fast rainbow for (seconds)", gl["celebrate_s"], 0, 3600)},
           "dock": {"enabled": await ask_yes("Bottle LED shows the dock (green on, red lifted)", dk["enabled"]),
                    "level_pct": await ask_int("Dock light level %", dk["level_pct"], 0, 100)},
           "clean": {"off_dock_s": await ask_int("Clean is done when the bottle is off the dock for (s, 0 = any lift)", cl["off_dock_s"], 0, 3600)}}
    for blk, key, label in [("dock", "present", "Docked colour"), ("dock", "lifted", "Lifted colour"), ("clean", "color", "Clean blink colour")]:
        cur = cfg[blk][key]
        v = await ask(f"{label} #RRGGBB", cur)
        out[blk][key] = v.upper() if len(v) == 7 and v.startswith("#") else cur
    await dev.apply(out)
    print(f"{C['g']}Saved.{C['x']}")


async def edit_led_map(dev):
    cfg = await dev.config()
    if "led_map" not in cfg:
        print(f"{C['r']}This firmware has no LED order setting (needs 0.3.1 or later).{C['x']}"); return
    print(f"\n{C['b']}LED order{C['x']}  Position of each symbol on the LED chain, 1-4. Each LED flashes white so you can check.")
    new = []
    for i, name in enumerate(["Drop", "Bell", "Bottle", "Trophy"]):
        await dev.identify(i)
        new.append(await ask_int(f"{name} is LED", cfg["led_map"][i] + 1, 1, 4) - 1)
    if sorted(new) != [0, 1, 2, 3]:
        print(f"{C['r']}Each position 1-4 must be used once. Nothing changed.{C['x']}"); return
    await dev.apply({"led_map": new})
    for i in range(4):
        await dev.identify(i); await asyncio.sleep(1.2)
    print(f"{C['g']}Saved. Each symbol flashed in turn: drop, bell, bottle, trophy.{C['x']}")


async def play_sounds(dev):
    while True:
        snd = (await ask(f"Play which sound ({', '.join(SOUNDS[1:])}), Enter to go back", "")).lower()
        if not snd:
            return
        if snd not in SOUNDS:
            print("  Unknown sound."); continue
        await dev.play(snd)


async def load_file(dev):
    path = await ask("JSON file to send", "example-config.json")
    try:
        with open(path, encoding="utf-8") as f:
            cfg = json.load(f)
    except (OSError, json.JSONDecodeError) as e:
        print(f"{C['r']}Could not read {path}: {e}{C['x']}")
        return
    cfg.pop("time", None)
    await dev.apply(cfg)
    await dev.set_time()
    print(f"{C['g']}Sent {path} and set the clock.{C['x']}")


async def save_file(dev):
    path = await ask("Save config to", "aqua-config.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(await dev.config(), f, indent=2)
    print(f"{C['g']}Saved to {path}.{C['x']}")


async def watch(dev, seconds=None):
    print(f"Watching live messages{' for %d s' % seconds if seconds else ''}. Press Ctrl+C to stop.")

    def live(line, msg):
        if msg and msg.get("schema") == "frost-aqua-status/1":
            show_status(msg)
        elif msg is None:
            pass  # log lines are printed by the logger already
    dev.t.listeners.append(live)
    try:
        if seconds:
            await asyncio.sleep(seconds)
        else:
            while True:
                await asyncio.sleep(1)
    except (KeyboardInterrupt, asyncio.CancelledError):
        pass
    finally:
        dev.t.listeners.remove(live)


# ------------------------------------------------------------------ automatic test
class TestRun:
    def __init__(self, on_result=None):
        self.results = []
        self.on_result = on_result

    def check(self, name, ok, detail=""):
        ok = bool(ok)
        self.results.append((name, ok))
        if self.on_result:
            self.on_result(name, ok, detail)
        mark = f"{C['g']}PASS{C['x']}" if ok else f"{C['r']}FAIL{C['x']}"
        print(f"  {mark}  {name}{('  ' + detail) if detail else ''}")
        return ok


def state_of(status, rid):
    return next(r for r in status["reminders"] if r["id"] == rid)


async def run_test(dev, with_escalation=False, with_ir=False, on_result=None, on_info=None, interactive=True):
    """on_result(name, ok, detail) and on_info(text) let a GUI follow the test."""
    T = TestRun(on_result)
    info = on_info or (lambda text: print(text))
    print(f"\n{C['b']}FROST Aqua self test{C['x']}")
    saved = await dev.config()

    s = await dev.status()
    T.check("Device answers get_status", s.get("schema") == "frost-aqua-status/1", f"fw {s.get('fw')}")
    c = await dev.config()
    T.check("Device answers get_config", [r["id"] for r in c["reminders"]] == ["drink", "clean", "bell"])

    r = await dev.set_time()
    s = await dev.status()
    T.check("Clock set from this PC", r.get("ok") and s.get("clock_set") and abs(s["time"] - time.time()) < 5)

    # bad documents must be rejected and change nothing
    for bad, why in [({"reminders": [{"id": "nope"}]}, "unknown id"),
                     ({"reminders": [{"id": "bell", "times": ["25:99"]}]}, "bad time"),
                     ({"reminders": [{"id": "drink", "mode": "weekly"}]}, "bad mode"),
                     ({"schema": "something/9"}, "wrong schema")]:
        rep = await dev.request({"schema": SCHEMA, **bad} if "schema" not in bad else bad, lambda m: "ok" in m)
        T.check(f"Rejects config with {why}", rep["ok"] is False, rep.get("error", ""))
    rep = await dev.request({"cmd": "dance"}, lambda m: "ok" in m)
    T.check("Rejects unknown command", rep["ok"] is False)

    if "sound" in saved:
        rep = await dev.request({"schema": SCHEMA, "reminders": [{"id": "drink", "sound": "kazoo"}]}, lambda m: "ok" in m)
        T.check("Rejects unknown sound", rep["ok"] is False, rep.get("error", ""))
        rep = await dev.request({"schema": SCHEMA, "sound": {"volume": 150}}, lambda m: "ok" in m)
        T.check("Rejects volume over 100", rep["ok"] is False, rep.get("error", ""))
        await dev.apply({"sound": {"volume": 33, "red_repeat_min": 7}, "reminders": [{"id": "bell", "sound": "melody"}]})
        c = await dev.config()
        T.check("Sound settings saved", c["sound"]["volume"] == 33 and c["sound"]["red_repeat_min"] == 7
                and next(x for x in c["reminders"] if x["id"] == "bell")["sound"] == "melody")
        rep = await dev.request({"cmd": "play", "sound": "robot", "volume": 60}, lambda m: "ok" in m)
        T.check("Play command accepted", rep["ok"] is True)
        if interactive and sys.stdin.isatty():
            await ask("    Listen: did the speaker make robot bleeps? Press Enter to continue")
        await asyncio.sleep(1.5)
        await dev.apply({"sound": {"enabled": False}})     # keep the trigger tests quiet

    # partial update keeps the other reminders
    await dev.apply({"reminders": [{"id": "bell", "enabled": True, "label": "Test bell", "mode": "daily", "times": ["03:33"],
                                    "yellow_after_min": 1, "red_after_min": 2}]})
    c = await dev.config()
    bell = next(x for x in c["reminders"] if x["id"] == "bell")
    T.check("Partial update changes only the bell", bell["label"] == "Test bell" and bell["times"] == ["03:33"]
            and next(x for x in c["reminders"] if x["id"] == "drink") == next(x for x in saved["reminders"] if x["id"] == "drink"))

    # trigger -> green, ack -> off
    has_goal = "goal" in saved
    await dev.apply({"ack": {"clears": "all"}})
    for rid in REMINDERS:
        await dev.apply({"reminders": [{"id": rid, "enabled": True}]})
        await dev.trigger(rid)
        s = await dev.status()
        T.check(f"{rid}: trigger makes it due" + (" (purple)" if rid == "clean" and has_goal else " (green)"), state_of(s, rid)["state"] == "green")
        if interactive and sys.stdin.isatty():
            look = "blinking purple" if rid == "clean" and has_goal else "green"
            await ask(f"    Look at the device: is the {REMINDERS[rid]} {look}? Press Enter to continue")
        before = state_of(s, rid)["acks"]
        if rid == "clean" and has_goal and saved["clean"]["off_dock_s"] > 0:
            s = await dev.ack()
            T.check("clean: a quick lift does not clear it", state_of(s, "clean")["state"] == "green")
            s = await dev.ack("clean")
        else:
            s = await dev.ack()
        T.check(f"{rid}: acknowledge turns it off", state_of(s, rid)["state"] == "off" and state_of(s, rid)["acks"] == before + 1)

    # ack clears all vs oldest
    await dev.apply({"ack": {"clears": "oldest"}})
    await dev.apply({"reminders": [{"id": "bell", "enabled": True}]})
    await dev.trigger("drink"); await asyncio.sleep(0.3); await dev.trigger("bell")
    s = await dev.ack()
    T.check("'oldest' clears only the first reminder", state_of(s, "drink")["state"] == "off" and state_of(s, "bell")["state"] == "green")
    await dev.apply({"ack": {"clears": "all"}})
    await dev.trigger("drink"); await dev.trigger("bell")
    s = await dev.ack()
    T.check("'all' clears every active reminder", all(state_of(s, x)["state"] == "off" for x in ("drink", "bell")))

    if "led_map" in saved:
        rep = await dev.request({"schema": SCHEMA, "led_map": [0, 0, 1, 2]}, lambda m: "ok" in m)
        T.check("Rejects an LED order with a repeated position", rep["ok"] is False, rep.get("error", ""))
        await dev.apply({"led_map": [0, 1, 2, 3]})
        c = await dev.config()
        T.check("LED order saved", c["led_map"] == [0, 1, 2, 3])
        rep = await dev.identify(0)
        T.check("Flash LED command accepted", rep.get("ok") is True)

    if has_goal:
        rep = await dev.request({"schema": SCHEMA, "goal": {"count": 0}}, lambda m: "ok" in m)
        T.check("Rejects goal count 0", rep["ok"] is False, rep.get("error", ""))
        s = await dev.status()
        today = s["goal"]["today"]
        await dev.apply({"goal": {"enabled": True, "count": today + 2}})
        await dev.trigger("drink"); s = await dev.ack()
        T.check("Drink acknowledge counts toward the goal", s["goal"]["today"] == today + 1 and not s["goal"]["reached"])
        await dev.trigger("drink"); s = await dev.ack()
        T.check("Trophy lights when the goal is reached", s["goal"]["reached"] is True, f"{s['goal']['today']} of {s['goal']['target']}")
        if interactive and sys.stdin.isatty():
            await ask("    Look at the device: is the trophy cycling through rainbow colours? Press Enter to continue")
        await dev.trigger("bell"); s2 = await dev.ack()
        T.check("Other reminders do not count", s2["goal"]["today"] == s["goal"]["today"])

    # disabled reminder never fires
    await dev.apply({"reminders": [{"id": "bell", "enabled": False}]})
    s = await dev.status()
    T.check("Disabled reminder shows disabled", state_of(s, "bell")["state"] == "disabled")

    if with_ir:
        info("IR test: the drop LED turns green now. Lift the bottle off the sensor within 30 s.")
        await dev.apply({"ack": {"edge": "lift"}})
        await dev.trigger("drink")
        ok = await wait_state(dev, "drink", "off", 30)
        T.check("Lifting the bottle acknowledges (IR edge)", ok)

    if with_escalation:
        info("Escalation test (about 2.5 min): drink goes green, yellow after 1 min, red after 2 min. Listen for its sound each time.")
        if "sound" in saved:
            await dev.apply({"sound": {"enabled": True, "volume": max(saved["sound"]["volume"], 50), "quiet": False}})
        await dev.apply({"reminders": [{"id": "drink", "enabled": True, "yellow_after_min": 1, "red_after_min": 2}]})
        await dev.trigger("drink")
        T.check("Turns yellow after 1 min", await wait_state(dev, "drink", "yellow", 75))
        T.check("Turns red after 2 min", await wait_state(dev, "drink", "red", 75))
        s = await dev.ack()
        T.check("Acknowledge from red turns it off", state_of(s, "drink")["state"] == "off" and state_of(s, "drink")["reached_red"] >= 1)

    # restore the original configuration
    restore = json.loads(json.dumps({k: saved[k] for k in ("brightness", "colors", "ack", "tz_offset_min", "reminders", "sound",
                                                          "goal", "dock", "clean", "led_map") if k in saved}))
    if "sound" in restore and "quiet" not in restore["sound"]:
        restore["sound"]["quiet"] = False
    for r in restore["reminders"]:
        if "window" not in r:
            r["window"] = False
    await dev.apply(restore)
    c = await dev.config()
    same = c["reminders"] == saved["reminders"] and c["ack"] == saved["ack"] and c.get("sound") == saved.get("sound") \
        and all(c.get(k) == saved.get(k) for k in ("goal", "dock", "clean", "led_map"))
    if not same:
        print("    now:  ", json.dumps(c["reminders"]), json.dumps(c["ack"]))
        print("    saved:", json.dumps(saved["reminders"]), json.dumps(saved["ack"]))
    T.check("Original configuration restored", same)

    passed = sum(ok for _, ok in T.results)
    col = C["g"] if passed == len(T.results) else C["r"]
    print(f"\n{col}{passed} of {len(T.results)} checks passed.{C['x']}")
    return passed == len(T.results)


async def wait_state(dev, rid, want, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        s = await dev.status()
        if state_of(s, rid)["state"] == want:
            return True
        await asyncio.sleep(2)
    return False


# ------------------------------------------------------------------ main menu
MENU = """
{b}FROST Aqua tool{x}  ({conn})
  1  Show status            6  Edit custom reminder (bell)
  2  Show config            7  LEDs, colours and acknowledge
  3  Set clock from PC      8  Trigger a reminder now
  4  Edit drink water       9  Acknowledge (same as lifting the bottle)
  5  Edit clean bottle     10  Watch live messages
 11  Send config from JSON file   12  Save config to JSON file
 13  Quick self test        14  Full test (IR lift + 2.5 min escalation)
 15  Show raw traffic on/off      16  Factory reset
 17  Sound settings         18  Play sounds
 19  Daily goal, dock LED, clean   20  Preview trophy rainbow
 21  LED order (which LED is which symbol)
  0  Quit"""


async def menu(dev, conn):
    while True:
        print(MENU.format(conn=conn, **C))
        choice = await ask("Choose")
        try:
            if choice == "1": show_status(await dev.status())
            elif choice == "2": show_config(await dev.config())
            elif choice == "3": print(await dev.set_time())
            elif choice == "4": await edit_reminder(dev, "drink")
            elif choice == "5": await edit_reminder(dev, "clean")
            elif choice == "6": await edit_reminder(dev, "bell")
            elif choice == "7": await edit_general(dev)
            elif choice == "8":
                rid = await ask("Which: drink, clean or bell", "drink")
                if rid in REMINDERS:
                    await dev.trigger(rid); show_status(await dev.status())
            elif choice == "9": show_status(await dev.ack())
            elif choice == "10": await watch(dev)
            elif choice == "11": await load_file(dev)
            elif choice == "12": await save_file(dev)
            elif choice == "13": await run_test(dev)
            elif choice == "14": await run_test(dev, with_escalation=True, with_ir=True)
            elif choice == "15":
                dev.verbose = not dev.verbose
                print(f"Raw traffic {'on' if dev.verbose else 'off'}.")
            elif choice == "16":
                if (await ask("Type RESET to erase the saved config")) == "RESET":
                    print(await dev.factory_reset()); print("The device restarts. Reconnect if you are on BLE.")
            elif choice == "17": await edit_sound(dev)
            elif choice == "18": await play_sounds(dev)
            elif choice == "19": await edit_goal(dev)
            elif choice == "20": print(await dev.celebrate())
            elif choice == "21": await edit_led_map(dev)
            elif choice == "0": return
        except (TimeoutError, asyncio.TimeoutError) as e:
            print(f"{C['r']}No answer from the device ({e}). Check the connection.{C['x']}")
        except RuntimeError as e:
            print(f"{C['r']}Device said: {e}{C['x']}")


async def pick_connection(args):
    if args.serial:
        return SerialTransport(args.serial)
    if args.ble:
        return BleTransport(args.ble)
    print("Scanning for FROST Aqua over Bluetooth...")
    found = await BleTransport.scan()
    for i, (d, name, rssi) in enumerate(found, 1):
        print(f"  {i}  {name}  {d.address}  {rssi} dBm")
    print("  s  Use a USB serial port instead")
    pick = await ask("Choose", "1" if found else "s")
    if pick.lower() == "s" or not found:
        try:
            from serial.tools import list_ports
            for p in list_ports.comports():
                print(f"  {p.device}  {p.description}")
        except ImportError:
            pass
        return SerialTransport(await ask("COM port", "COM8"))
    return BleTransport(found[int(pick) - 1][0].address)


async def main():
    ap = argparse.ArgumentParser(description="FROST Aqua configuration and test tool")
    ap.add_argument("--serial", help="USB serial port, e.g. COM8 or /dev/ttyACM0")
    ap.add_argument("--ble", help="BLE name (FROST Aqua-XXXX) or address")
    ap.add_argument("--test", action="store_true", help="run the quick self test and exit")
    ap.add_argument("--full-test", action="store_true", help="run the full test (IR lift + escalation) and exit")
    args = ap.parse_args()

    t = await pick_connection(args)
    conn = await t.open()
    dev = Aqua(t)
    print(f"{C['g']}Connected over {conn}.{C['x']}")
    try:
        await asyncio.sleep(0.5)
        await dev.set_time()
        show_status(await dev.status())
        if args.test or args.full_test:
            ok = await run_test(dev, with_escalation=args.full_test, with_ir=args.full_test)
            sys.exit(0 if ok else 1)
        await menu(dev, conn)
    finally:
        await t.close()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print("\nBye.")
