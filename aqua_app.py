#!/usr/bin/env python3
"""
FROST Aqua desktop app (Tkinter).

Connects to the FROST Aqua reminder firmware over Bluetooth LE or USB serial,
shows the four LEDs live, edits every reminder setting and runs the self test.

Install:  python -m pip install bleak pyserial
Run:      python aqua_app.py
Needs aqua_tool.py in the same folder.
"""

import asyncio
import colorsys
import json
import os
import math
import threading
import time
import tkinter as tk
from datetime import datetime
from tkinter import ttk, messagebox, filedialog

import aqua_tool as at
import updater

# Version and update source. The GitHub release workflow overwrites both lines when it builds the .exe.
APP_VERSION = "0.0.0"
UPDATE_REPO = "frost-active/frost-aqua-tool"

# ------------------------------------------------------------------ palette (FROST app colours)
NAVY = "#041828"
NAVY_2 = "#0B2538"
PANEL = "#FFFFFF"
BG = "#F5FAFE"
TINT = "#EAF5FC"
INK = "#12222B"
MUT = "#6C7A85"
LINE = "#DCE6EE"
BLUE = "#3A9ED7"
BLUE_DEEP = "#2A80B5"
OK = "#1D9E75"
ERR = "#C0392B"
FONT = "Segoe UI"
MONO = "Consolas"

LED_POS = {0: (-1, -1), 1: (1, -1), 2: (-1, 1), 3: (1, 1)}   # TL, TR, BL, BR
LED_NAME = {0: "Drop", 1: "Bell", 2: "Bottle", 3: "Trophy"}
REM_ORDER = ["drink", "clean", "bell"]
REM_TITLE = {"drink": "Drink water", "clean": "Clean bottle", "bell": "Custom reminder"}


def hex_rgb(h):
    h = h.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def mix(c1, c2, k):
    a, b = hex_rgb(c1), hex_rgb(c2)
    return "#%02x%02x%02x" % tuple(int(a[i] + (b[i] - a[i]) * k) for i in range(3))


# ------------------------------------------------------------------ asyncio worker thread
class Worker:
    """Runs an asyncio loop in a thread; the GUI submits coroutines and gets results back on the Tk thread."""

    def __init__(self, root):
        self.root = root
        self.loop = asyncio.new_event_loop()
        threading.Thread(target=self.loop.run_forever, daemon=True).start()

    def run(self, coro, done=None, fail=None):
        fut = asyncio.run_coroutine_threadsafe(coro, self.loop)

        def finished(f):
            try:
                res = f.result()
            except Exception as e:  # noqa: BLE001 - report every failure in the GUI
                if fail:
                    self.root.after(0, fail, e)
                return
            if done:
                self.root.after(0, done, res)
        fut.add_done_callback(finished)
        return fut


# ------------------------------------------------------------------ device preview
class Preview(tk.Canvas):
    def __init__(self, master):
        super().__init__(master, width=300, height=300, bg=NAVY, highlightthickness=0)
        self.states = {i: ("off", "#000000") for i in range(4)}
        self.t0 = time.monotonic()
        self.draw_static()
        self.tick()

    def draw_static(self):
        c, r = 150, 132
        self.create_oval(c - r, c - r, c + r, c + r, fill="#141B21", outline="#2B3640", width=2)
        self.create_oval(c - 92, c - 92, c + 92, c + 92, fill="#05080A", outline="#2B3640", width=2)
        self.create_line(c, c - 82, c, c + 82, fill="#1A2229", width=3)
        self.create_line(c - 82, c, c + 82, c, fill="#1A2229", width=3)
        self.leds = {}
        for i, (dx, dy) in LED_POS.items():
            x, y = c + dx * 42, c + dy * 42
            halo = self.create_oval(x - 30, y - 30, x + 30, y + 30, fill="#05080A", outline="")
            core = self.create_oval(x - 17, y - 17, x + 17, y + 17, fill="#141A1F", outline="#222B33")
            label = self.create_text(x, y + 1, text=LED_NAME[i], fill="#55616B", font=(FONT, 8, "bold"))
            self.leds[i] = (halo, core, label)

    def set_led(self, idx, state, color):
        self.states[idx] = (state, color)

    def tick(self):
        now = time.monotonic()
        for i, (halo, core, label) in self.leds.items():
            state, color = self.states[i]
            if state == "yellow":
                k = 0.15 + 0.85 * (0.5 - 0.5 * math.cos(2 * math.pi * ((now % 2.0) / 2.0)))
            elif state == "red":
                k = 1.0 if (now % 0.8) < 0.4 else 0.0
            elif state == "green":
                k = 1.0
            elif state == "blink":                       # clean bottle: 1 s blink
                k = 1.0 if (now % 1.0) < 0.5 else 0.0
            elif state == "dim":                         # dock indicator
                k = 0.55
            elif state in ("rainbow", "rainbow_slow"):    # trophy
                period, k = (1.2, 1.0 if (now % 0.3) < 0.15 else 0.65) if state == "rainbow" else (8.0, 0.6)
                r, g_, b = colorsys.hsv_to_rgb((now % period) / period, 1, 1)
                color = "#%02X%02X%02X" % (int(r * 255), int(g_ * 255), int(b * 255))
            else:
                k = 0.0
            if k <= 0.01:
                self.itemconfigure(core, fill="#141A1F", outline="#222B33")
                self.itemconfigure(halo, fill="#05080A")
                self.itemconfigure(label, fill="#55616B")
            else:
                self.itemconfigure(core, fill=mix("#141A1F", mix(color, "#FFFFFF", 0.35), k), outline=mix("#222B33", color, k))
                self.itemconfigure(halo, fill=mix("#05080A", color, 0.35 * k))
                self.itemconfigure(label, fill=mix("#55616B", NAVY, k))
        self.after(40, self.tick)


# ------------------------------------------------------------------ reminder editor
class ReminderEditor(ttk.Frame):
    def __init__(self, master, app, rid):
        super().__init__(master, style="Card.TFrame", padding=14)
        self.app, self.rid = app, rid
        v = self.v = {
            "enabled": tk.BooleanVar(), "label": tk.StringVar(), "mode": tk.StringVar(value="interval"),
            "interval": tk.IntVar(value=45), "win_on": tk.BooleanVar(), "win_start": tk.StringVar(value="08:00"),
            "win_end": tk.StringVar(value="20:00"), "times": tk.StringVar(value="09:00"),
            "yellow": tk.IntVar(value=10), "red": tk.IntVar(value=20), "led": tk.StringVar(value="0"),
            "sound": tk.StringVar(value={"drink": "bubble", "clean": "chime", "bell": "robot"}[rid]),
        }
        head = ttk.Frame(self, style="Card.TFrame")
        head.grid(row=0, column=0, columnspan=4, sticky="ew", pady=(0, 8))
        ttk.Label(head, text=REM_TITLE[rid], style="CardTitle.TLabel").pack(side="left")
        self.state_lbl = ttk.Label(head, text="", style="Pill.TLabel")
        self.state_lbl.pack(side="left", padx=10)
        ttk.Checkbutton(head, text="Enabled", variable=v["enabled"]).pack(side="right")

        row = 1
        def lbl(text, r, c=0):
            ttk.Label(self, text=text, style="Field.TLabel").grid(row=r, column=c, sticky="w", padx=(0, 8), pady=4)

        lbl("Label", row); ttk.Entry(self, textvariable=v["label"], width=24).grid(row=row, column=1, columnspan=3, sticky="ew"); row += 1
        lbl("Schedule", row)
        mode = ttk.Frame(self, style="Card.TFrame"); mode.grid(row=row, column=1, columnspan=3, sticky="w")
        ttk.Radiobutton(mode, text="Repeat every", value="interval", variable=v["mode"], command=self.refresh).pack(side="left")
        ttk.Radiobutton(mode, text="Daily at set times", value="daily", variable=v["mode"], command=self.refresh).pack(side="left", padx=(12, 0))
        row += 1

        self.int_row = ttk.Frame(self, style="Card.TFrame"); self.int_row.grid(row=row, column=1, columnspan=3, sticky="w", pady=2)
        ttk.Spinbox(self.int_row, from_=1, to=10080, textvariable=v["interval"], width=6).pack(side="left")
        ttk.Label(self.int_row, text="minutes", style="Field.TLabel").pack(side="left", padx=6)
        ttk.Checkbutton(self.int_row, text="only from", variable=v["win_on"], command=self.refresh).pack(side="left", padx=(12, 4))
        self.ws = ttk.Entry(self.int_row, textvariable=v["win_start"], width=6); self.ws.pack(side="left")
        ttk.Label(self.int_row, text="to", style="Field.TLabel").pack(side="left", padx=4)
        self.we = ttk.Entry(self.int_row, textvariable=v["win_end"], width=6); self.we.pack(side="left")

        self.day_row = ttk.Frame(self, style="Card.TFrame"); self.day_row.grid(row=row, column=1, columnspan=3, sticky="w", pady=2)
        ttk.Entry(self.day_row, textvariable=v["times"], width=30).pack(side="left")
        ttk.Label(self.day_row, text="HH:MM, comma separated", style="Hint.TLabel").pack(side="left", padx=6)
        row += 1

        self.yl = ttk.Label(self, text="Turns yellow after", style="Field.TLabel")
        self.yl.grid(row=row, column=0, sticky="w", padx=(0, 8), pady=4)
        f = self.yrow = ttk.Frame(self, style="Card.TFrame"); f.grid(row=row, column=1, columnspan=3, sticky="w")
        self.clean_note = ttk.Label(self, text="", style="Hint.TLabel")
        self.clean_note.grid(row=row, column=1, columnspan=3, sticky="w")
        ttk.Spinbox(f, from_=0, to=1440, textvariable=v["yellow"], width=6).pack(side="left")
        ttk.Label(f, text="min    red after", style="Field.TLabel").pack(side="left", padx=6)
        ttk.Spinbox(f, from_=0, to=1440, textvariable=v["red"], width=6).pack(side="left")
        ttk.Label(f, text="min", style="Field.TLabel").pack(side="left", padx=6)
        row += 1

        lbl("LED", row)
        ttk.Combobox(self, textvariable=v["led"], width=14, state="readonly",
                     values=[f"{i} {LED_NAME[i]}" for i in range(4)]).grid(row=row, column=1, sticky="w")
        row += 1

        lbl("Sound", row)
        sf = ttk.Frame(self, style="Card.TFrame"); sf.grid(row=row, column=1, columnspan=3, sticky="w")
        ttk.Combobox(sf, textvariable=v["sound"], width=12, state="readonly", values=at.SOUNDS).pack(side="left")
        ttk.Button(sf, text="\u25B6 Play", width=7, command=lambda: app.cmd_play(v["sound"].get())).pack(side="left", padx=8)
        self.snd_hint = ttk.Label(sf, text="once on green, twice on yellow, after the alarm on red", style="Hint.TLabel")
        self.snd_hint.pack(side="left")
        row += 1

        b = ttk.Frame(self, style="Card.TFrame"); b.grid(row=row, column=0, columnspan=4, sticky="ew", pady=(10, 0))
        ttk.Button(b, text="Save to device", style="Accent.TButton", command=self.save).pack(side="left")
        ttk.Button(b, text="Trigger now", command=lambda: app.cmd_trigger(rid)).pack(side="left", padx=8)
        if rid == "clean":
            ttk.Button(b, text="Mark cleaned", command=lambda: app.cmd_ack_one("clean")).pack(side="left")
        self.columnconfigure(3, weight=1)
        self.columnconfigure(0, minsize=120)
        self.refresh()

    def refresh(self):
        purple = self.rid == "clean" and self.app.has_goal
        if purple:
            self.yl.grid_remove(); self.yrow.grid_remove(); self.clean_note.grid()
            off = (self.app.config or {}).get("clean", {}).get("off_dock_s", 60)
            self.clean_note.configure(text=f"Blinks purple until the bottle is off the dock for {off} s (or press Mark cleaned).")
            self.snd_hint.configure(text="plays when it is due")
        else:
            self.clean_note.grid_remove(); self.yl.grid(); self.yrow.grid()
        if self.v["mode"].get() == "interval":
            self.day_row.grid_remove(); self.int_row.grid()
        else:
            self.int_row.grid_remove(); self.day_row.grid()
        st = "normal" if self.v["win_on"].get() else "disabled"
        self.ws.configure(state=st); self.we.configure(state=st)

    def load(self, r):
        v = self.v
        v["enabled"].set(r["enabled"]); v["label"].set(r["label"]); v["mode"].set(r["mode"])
        v["interval"].set(r.get("interval_min") or 45)
        w = r.get("window")
        v["win_on"].set(bool(w))
        if w:
            v["win_start"].set(w["start"]); v["win_end"].set(w["end"])
        v["times"].set(", ".join(r.get("times") or ["09:00"]))
        v["yellow"].set(r["yellow_after_min"]); v["red"].set(r["red_after_min"])
        v["led"].set(f"{r['led']} {LED_NAME.get(r['led'], '')}")
        if "sound" in r:
            v["sound"].set(r["sound"])
        self.refresh()

    def show_state(self, state):
        colors = {"green": OK, "yellow": "#B9770E", "red": ERR}
        text = {"off": "idle", "disabled": "disabled"}.get(state, state)
        if self.rid == "clean" and self.app.has_goal and state == "green":
            text, colors["green"] = "due (purple)", "#8E2DE2"
        self.state_lbl.configure(text=f"  {text}  ", foreground=colors.get(state, MUT))

    def collect(self):
        v = self.v
        try:
            y, r, iv = int(v["yellow"].get()), int(v["red"].get()), int(v["interval"].get())
        except (tk.TclError, ValueError):
            raise ValueError("Minutes must be whole numbers.")
        if r < y:
            raise ValueError("Red must come after yellow.")
        out = {"id": self.rid, "enabled": v["enabled"].get(), "label": v["label"].get()[:23],
               "mode": v["mode"].get(), "yellow_after_min": y, "red_after_min": r,
               "led": int(v["led"].get().split()[0])}
        if self.app.has_sound:
            out["sound"] = v["sound"].get()
        if out["mode"] == "interval":
            if iv < 1:
                raise ValueError("Repeat interval must be at least 1 minute.")
            out["interval_min"] = iv
            if v["win_on"].get():
                s, e = v["win_start"].get().strip(), v["win_end"].get().strip()
                if not (at.valid_hhmm(s) and at.valid_hhmm(e)):
                    raise ValueError("Active hours must be HH:MM, for example 08:00.")
                out["window"] = {"start": s, "end": e}
            else:
                out["window"] = False
        else:
            times = [t.strip() for t in v["times"].get().split(",") if t.strip()]
            if not times or len(times) > 8 or not all(at.valid_hhmm(t) for t in times):
                raise ValueError("Times must be HH:MM, comma separated, up to 8.")
            out["times"] = times
        return out

    def save(self):
        try:
            doc = {"reminders": [self.collect()]}
        except ValueError as e:
            messagebox.showerror("Check the values", str(e)); return
        self.app.apply(doc, f"{REM_TITLE[self.rid]} saved")


# ------------------------------------------------------------------ main window
class App:
    def __init__(self, root):
        self.root = root
        self.w = Worker(root)
        self.transport = None
        self.dev = None
        self.config = None
        self.has_sound = False
        self.has_goal = False
        self.poll_job = None
        self.ble_found = []
        root.title("FROST Aqua")
        root.geometry("1240x780")
        root.minsize(980, 680)
        root.configure(bg=BG)
        self.styles()
        self.build()
        self.set_connected(False)
        self.refresh_ports()

    # ---------- styling
    def styles(self):
        s = ttk.Style(self.root)
        s.theme_use("clam")
        s.configure(".", font=(FONT, 10), background=BG, foreground=INK)
        s.configure("TFrame", background=BG)
        s.configure("Card.TFrame", background=PANEL)
        s.configure("Top.TFrame", background=NAVY)
        s.configure("Side.TFrame", background=NAVY)
        s.configure("Top.TLabel", background=NAVY, foreground="#E6F3FB", font=(FONT, 10))
        s.configure("Brand.TLabel", background=NAVY, foreground="#FFFFFF", font=(FONT, 15, "bold"))
        s.configure("Side.TLabel", background=NAVY, foreground="#CFE3F0", font=(FONT, 10))
        s.configure("SideHead.TLabel", background=NAVY, foreground="#8FB0C6", font=(FONT, 9, "bold"))
        s.configure("SideVal.TLabel", background=NAVY, foreground="#FFFFFF", font=(FONT, 10, "bold"))
        s.configure("CardTitle.TLabel", background=PANEL, foreground=INK, font=(FONT, 12, "bold"))
        s.configure("Field.TLabel", background=PANEL, foreground=MUT, font=(FONT, 10))
        s.configure("Hint.TLabel", background=PANEL, foreground=MUT, font=(FONT, 9))
        s.configure("Pill.TLabel", background=TINT, font=(FONT, 9, "bold"))
        s.configure("TCheckbutton", background=PANEL)
        s.configure("TRadiobutton", background=PANEL)
        s.configure("TButton", padding=(12, 6), background=PANEL, bordercolor=LINE, font=(FONT, 10))
        s.map("TButton", background=[("active", TINT)])
        s.configure("Accent.TButton", background=BLUE, foreground="#FFFFFF", bordercolor=BLUE, font=(FONT, 10, "bold"))
        s.map("Accent.TButton", background=[("active", BLUE_DEEP), ("disabled", "#9BC7E3")])
        s.configure("Side.TButton", background=NAVY_2, foreground="#E6F3FB", bordercolor="#1E3A50")
        s.map("Side.TButton", background=[("active", "#16405E")])
        s.configure("TNotebook", background=BG, borderwidth=0)
        s.configure("TNotebook.Tab", padding=(16, 8), font=(FONT, 10, "bold"))
        s.map("TNotebook.Tab", background=[("selected", PANEL)], foreground=[("selected", BLUE_DEEP)])
        s.configure("Treeview", rowheight=24, font=(FONT, 10))

    # ---------- layout
    def build(self):
        top = self.top_bar = ttk.Frame(self.root, style="Top.TFrame", padding=(16, 10))
        top.pack(fill="x")
        ttk.Label(top, text="FROST Aqua", style="Brand.TLabel").pack(side="left")
        ttk.Label(top, text=f"v{APP_VERSION}", style="Top.TLabel").pack(side="left", padx=(6, 0))
        self.conn_lbl = ttk.Label(top, text="Not connected", style="Top.TLabel")
        self.conn_lbl.pack(side="left", padx=16)

        self.btn_connect = ttk.Button(top, text="Connect", style="Accent.TButton", command=self.connect)
        self.btn_connect.pack(side="right")
        self.btn_disc = ttk.Button(top, text="Disconnect", command=self.disconnect)
        self.btn_disc.pack(side="right", padx=6)
        self.target = tk.StringVar()
        self.target_box = ttk.Combobox(top, textvariable=self.target, width=34)
        self.target_box.pack(side="right", padx=6)
        ttk.Button(top, text="Scan BLE", command=self.scan).pack(side="right")
        ttk.Button(top, text="COM ports", command=self.refresh_ports).pack(side="right", padx=6)

        body = ttk.Frame(self.root)
        body.pack(fill="both", expand=True)

        side = ttk.Frame(body, style="Side.TFrame", padding=16)
        side.pack(side="left", fill="y")
        self.preview = Preview(side)
        self.preview.pack()
        self.info = {}
        grid = ttk.Frame(side, style="Side.TFrame"); grid.pack(fill="x", pady=(12, 8))
        for i, (k, t) in enumerate([("bottle", "BOTTLE"), ("goal", "GOAL TODAY"), ("clock", "CLOCK"), ("fw", "FIRMWARE"), ("up", "UPTIME")]):
            ttk.Label(grid, text=t, style="SideHead.TLabel").grid(row=i, column=0, sticky="w", pady=2)
            self.info[k] = ttk.Label(grid, text="-", style="SideVal.TLabel")
            self.info[k].grid(row=i, column=1, sticky="w", padx=12)
        self.rem_rows = {}
        rg = ttk.Frame(side, style="Side.TFrame"); rg.pack(fill="x", pady=(6, 10))
        for i, rid in enumerate(REM_ORDER):
            ttk.Label(rg, text=REM_TITLE[rid], style="Side.TLabel").grid(row=i, column=0, sticky="w", pady=2)
            self.rem_rows[rid] = ttk.Label(rg, text="-", style="SideVal.TLabel")
            self.rem_rows[rid].grid(row=i, column=1, sticky="w", padx=12)
        self.side_btns = []
        for text, cmd in [("Acknowledge (lift bottle)", self.cmd_ack), ("Set clock from this PC", self.cmd_time),
                          ("Refresh", self.refresh_all)]:
            b = ttk.Button(side, text=text, style="Side.TButton", command=cmd)
            b.pack(fill="x", pady=3)
            self.side_btns.append(b)

        main = ttk.Frame(body, padding=(14, 12))
        main.pack(side="left", fill="both", expand=True)
        self.nb = ttk.Notebook(main)
        self.nb.pack(fill="both", expand=True)

        # reminders tab
        tab_r = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab_r, text="Reminders")
        canvas = tk.Canvas(tab_r, bg=BG, highlightthickness=0)
        sb = ttk.Scrollbar(tab_r, orient="vertical", command=canvas.yview)
        inner = ttk.Frame(canvas)
        inner.bind("<Configure>", lambda e: canvas.configure(scrollregion=canvas.bbox("all")))
        win = canvas.create_window((0, 0), window=inner, anchor="nw")
        canvas.bind("<Configure>", lambda e: canvas.itemconfigure(win, width=e.width))
        canvas.configure(yscrollcommand=sb.set)
        canvas.pack(side="left", fill="both", expand=True); sb.pack(side="right", fill="y")
        canvas.bind_all("<MouseWheel>", lambda e: canvas.yview_scroll(int(-e.delta / 120), "units"))
        self.editors = {}
        for rid in REM_ORDER:
            ed = ReminderEditor(inner, self, rid)
            ed.pack(fill="x", pady=(0, 12))
            self.editors[rid] = ed

        # LEDs and acknowledge tab
        tab_g = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab_g, text="LEDs and acknowledge")
        self.build_general(tab_g)

        # goal and dock tab
        tab_d = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab_d, text="Trophy and bottle")
        self.build_goal(tab_d)

        # updates tab
        self.upd_path = updater.settings_path()
        self.upd_cfg = updater.load_settings(self.upd_path, {
            "check_url": updater.default_check_url(UPDATE_REPO), "build_url": "", "auto_check": True})
        if not self.upd_cfg.get("check_url"):          # an empty saved link falls back to this repo
            self.upd_cfg["check_url"] = updater.default_check_url(UPDATE_REPO)
        tab_u = ttk.Frame(self.nb, padding=10)
        self.build_updates(tab_u)

        # sound tab
        tab_s = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab_s, text="Sound")
        self.build_sound(tab_s)

        # test tab
        tab_t = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab_t, text="Test")
        self.build_test(tab_t)

        # log tab
        tab_l = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab_l, text="Log")
        self.nb.add(tab_u, text="Settings")
        self.log = tk.Text(tab_l, font=(MONO, 9), bg="#0B1620", fg="#CFE3F0", insertbackground="#CFE3F0",
                           relief="flat", wrap="word")
        self.log.pack(fill="both", expand=True)
        self.log.tag_configure("tx", foreground="#7CC4F0")
        self.log.tag_configure("err", foreground="#FF7B6B")
        lb = ttk.Frame(tab_l); lb.pack(fill="x", pady=(8, 0))
        ttk.Button(lb, text="Clear log", command=lambda: self.log.delete("1.0", "end")).pack(side="left")
        self.raw = tk.StringVar()
        ttk.Entry(lb, textvariable=self.raw, font=(MONO, 10)).pack(side="left", fill="x", expand=True, padx=8)
        ttk.Button(lb, text="Send JSON", command=self.send_raw).pack(side="left")

        self.status_bar = ttk.Label(self.root, text="", anchor="w", padding=(12, 4))
        self.status_bar.pack(fill="x", side="bottom")

    def build_general(self, parent):
        card = ttk.Frame(parent, style="Card.TFrame", padding=16)
        card.pack(fill="x")
        self.g = {"brightness": tk.IntVar(value=120), "green": tk.StringVar(), "yellow": tk.StringVar(), "red": tk.StringVar(),
                  "edge": tk.StringVar(value="lift"), "low": tk.BooleanVar(value=True), "debounce": tk.IntVar(value=80),
                  "clears": tk.StringVar(value="all")}
        ttk.Label(card, text="LEDs", style="CardTitle.TLabel").grid(row=0, column=0, sticky="w", pady=(0, 8))
        ttk.Label(card, text="Brightness", style="Field.TLabel").grid(row=1, column=0, sticky="w")
        sc = tk.Scale(card, from_=0, to=255, orient="horizontal", variable=self.g["brightness"], length=260,
                      bg=PANEL, highlightthickness=0, troughcolor=TINT, activebackground=BLUE, bd=0)
        sc.grid(row=1, column=1, columnspan=3, sticky="w")
        self.swatch = {}
        for i, (k, t) in enumerate([("green", "Just due"), ("yellow", "Not acknowledged"), ("red", "Overdue")]):
            ttk.Label(card, text=f"{t} ({k})", style="Field.TLabel").grid(row=2 + i, column=0, sticky="w", pady=4)
            sw = tk.Label(card, width=4, bg="#000000", relief="flat", cursor="hand2")
            sw.grid(row=2 + i, column=1, sticky="w")
            sw.bind("<Button-1>", lambda e, key=k: self.pick_color(key))
            self.swatch[k] = sw
            ttk.Entry(card, textvariable=self.g[k], width=10).grid(row=2 + i, column=2, sticky="w", padx=8)
            self.g[k].trace_add("write", lambda *_a, key=k: self.update_swatch(key))

        ttk.Separator(card).grid(row=5, column=0, columnspan=4, sticky="ew", pady=12)
        ttk.Label(card, text="Acknowledge with the IR sensor", style="CardTitle.TLabel").grid(row=6, column=0, columnspan=3, sticky="w", pady=(0, 8))
        ttk.Label(card, text="Acknowledge when the bottle is", style="Field.TLabel").grid(row=7, column=0, sticky="w")
        f = ttk.Frame(card, style="Card.TFrame"); f.grid(row=7, column=1, columnspan=3, sticky="w")
        for val, text in [("lift", "lifted"), ("place", "placed back"), ("any", "lifted or placed")]:
            ttk.Radiobutton(f, text=text, value=val, variable=self.g["edge"]).pack(side="left", padx=(0, 12))
        ttk.Label(card, text="One acknowledge clears", style="Field.TLabel").grid(row=8, column=0, sticky="w", pady=6)
        f2 = ttk.Frame(card, style="Card.TFrame"); f2.grid(row=8, column=1, columnspan=3, sticky="w")
        ttk.Radiobutton(f2, text="all active reminders", value="all", variable=self.g["clears"]).pack(side="left", padx=(0, 12))
        ttk.Radiobutton(f2, text="only the oldest", value="oldest", variable=self.g["clears"]).pack(side="left")
        ttk.Checkbutton(card, text="Sensor output is LOW when the bottle is present", variable=self.g["low"]).grid(row=9, column=0, columnspan=3, sticky="w", pady=4)
        ttk.Label(card, text="Debounce (ms)", style="Field.TLabel").grid(row=10, column=0, sticky="w")
        ttk.Spinbox(card, from_=10, to=2000, textvariable=self.g["debounce"], width=8).grid(row=10, column=1, sticky="w")

        b = ttk.Frame(card, style="Card.TFrame"); b.grid(row=11, column=0, columnspan=4, sticky="w", pady=(14, 0))
        ttk.Button(b, text="Save to device", style="Accent.TButton", command=self.save_general).pack(side="left")

        lm = ttk.Frame(parent, style="Card.TFrame", padding=16)
        lm.pack(fill="x", pady=(12, 0))
        ttk.Label(lm, text="LED order", style="CardTitle.TLabel").grid(row=0, column=0, columnspan=4, sticky="w")
        ttk.Label(lm, text="Which LED on the chain sits behind each symbol. Press Flash to check: that symbol should blink white.",
                  style="Hint.TLabel", wraplength=640).grid(row=1, column=0, columnspan=8, sticky="w", pady=(2, 8))
        self.lm = [tk.StringVar(value=str(v + 1)) for v in (3, 2, 0, 1)]
        for i, name in enumerate(["Drop", "Bell", "Bottle", "Trophy"]):
            ttk.Label(lm, text=name, style="Field.TLabel").grid(row=2, column=i * 2, sticky="e", padx=(0 if i == 0 else 18, 4))
            f = ttk.Frame(lm, style="Card.TFrame"); f.grid(row=2, column=i * 2 + 1, sticky="w")
            ttk.Combobox(f, textvariable=self.lm[i], values=["1", "2", "3", "4"], width=3, state="readonly").pack(side="left")
            ttk.Button(f, text="Flash", width=6, command=lambda n=i: self.cmd_identify(n)).pack(side="left", padx=4)
        self.lm_note = ttk.Label(lm, text="", style="Hint.TLabel")
        self.lm_note.grid(row=3, column=0, columnspan=8, sticky="w", pady=(6, 0))
        ttk.Button(lm, text="Save LED order", style="Accent.TButton", command=self.save_led_map).grid(row=4, column=0, columnspan=3, sticky="w", pady=(10, 0))


    def build_goal(self, parent):
        self.d = {"goal_on": tk.BooleanVar(value=True), "count": tk.IntVar(value=8), "celebrate": tk.IntVar(value=30),
                  "dock_on": tk.BooleanVar(value=True), "present": tk.StringVar(value="#00FF40"),
                  "lifted": tk.StringVar(value="#FF1000"), "level": tk.IntVar(value=40),
                  "clean": tk.StringVar(value="#A000FF"), "off": tk.IntVar(value=60)}
        D = self.d
        card = ttk.Frame(parent, style="Card.TFrame", padding=16)
        card.pack(fill="x")
        ttk.Label(card, text="Trophy: daily drink goal", style="CardTitle.TLabel").grid(row=0, column=0, columnspan=3, sticky="w", pady=(0, 8))
        self.goal_note = ttk.Label(card, text="", style="Hint.TLabel")
        self.goal_note.grid(row=0, column=3, sticky="w")
        ttk.Checkbutton(card, text="Light the trophy when the goal is reached", variable=D["goal_on"]).grid(row=1, column=0, columnspan=3, sticky="w", pady=4)
        ttk.Label(card, text="Drinks per day", style="Field.TLabel").grid(row=2, column=0, sticky="w")
        gf = ttk.Frame(card, style="Card.TFrame"); gf.grid(row=2, column=1, columnspan=3, sticky="w")
        ttk.Spinbox(gf, from_=1, to=50, textvariable=D["count"], width=5).pack(side="left")
        ttk.Label(gf, text="acknowledged drink reminders", style="Field.TLabel").pack(side="left", padx=6)
        self.goal_hint = ttk.Label(gf, text="", style="Hint.TLabel"); self.goal_hint.pack(side="left", padx=6)
        ttk.Label(card, text="Celebrate for", style="Field.TLabel").grid(row=3, column=0, sticky="w", pady=6)
        cf = ttk.Frame(card, style="Card.TFrame"); cf.grid(row=3, column=1, columnspan=3, sticky="w")
        ttk.Spinbox(cf, from_=0, to=3600, textvariable=D["celebrate"], width=5).pack(side="left")
        ttk.Label(cf, text="s of fast rainbow, then a soft rainbow until midnight", style="Field.TLabel").pack(side="left", padx=6)
        gb = ttk.Frame(card, style="Card.TFrame"); gb.grid(row=4, column=0, columnspan=4, sticky="w", pady=(8, 0))
        ttk.Button(gb, text="Preview trophy", command=self.cmd_celebrate).pack(side="left")
        ttk.Button(gb, text="Reset today's count", command=self.cmd_goal_reset).pack(side="left", padx=8)

        card2 = ttk.Frame(parent, style="Card.TFrame", padding=16)
        card2.pack(fill="x", pady=12)
        ttk.Label(card2, text="Bottle LED", style="CardTitle.TLabel").grid(row=0, column=0, columnspan=3, sticky="w", pady=(0, 8))
        ttk.Checkbutton(card2, text="Show whether the bottle is on the dock", variable=D["dock_on"]).grid(row=1, column=0, columnspan=3, sticky="w", pady=4)
        self.dsw = {}
        for i, (k, t) in enumerate([("present", "On the dock"), ("lifted", "Lifted"), ("clean", "Time to clean (blinks)")]):
            ttk.Label(card2, text=t, style="Field.TLabel").grid(row=2 + i, column=0, sticky="w", pady=4)
            sw = tk.Label(card2, width=4, bg=D[k].get(), relief="flat", cursor="hand2")
            sw.grid(row=2 + i, column=1, sticky="w")
            sw.bind("<Button-1>", lambda e, key=k: self.pick_dcolor(key))
            self.dsw[k] = sw
            ttk.Entry(card2, textvariable=D[k], width=10).grid(row=2 + i, column=2, sticky="w", padx=8)
            D[k].trace_add("write", lambda *_a, key=k: self.update_dswatch(key))
        ttk.Label(card2, text="Dock light level", style="Field.TLabel").grid(row=5, column=0, sticky="w")
        tk.Scale(card2, from_=0, to=100, orient="horizontal", variable=D["level"], length=200, bg=PANEL,
                 highlightthickness=0, troughcolor=TINT, activebackground=BLUE, bd=0).grid(row=5, column=1, columnspan=3, sticky="w")
        ttk.Label(card2, text="Cleaning is done after", style="Field.TLabel").grid(row=6, column=0, sticky="w", pady=6)
        of = ttk.Frame(card2, style="Card.TFrame"); of.grid(row=6, column=1, columnspan=3, sticky="w")
        ttk.Spinbox(of, from_=0, to=3600, textvariable=D["off"], width=5).pack(side="left")
        ttk.Label(of, text="s off the dock  (0 = any lift clears it)", style="Field.TLabel").pack(side="left", padx=6)
        ttk.Button(card2, text="Save to device", style="Accent.TButton", command=self.save_goal).grid(row=7, column=0, sticky="w", pady=(14, 0))

    def update_dswatch(self, key):
        v = self.d[key].get().strip()
        if len(v) == 7 and v.startswith("#"):
            try:
                self.dsw[key].configure(bg=v)
            except tk.TclError:
                pass

    def pick_dcolor(self, key):
        from tkinter import colorchooser
        c = colorchooser.askcolor(color=self.d[key].get() or "#FFFFFF", title="Colour")
        if c and c[1]:
            self.d[key].set(c[1].upper())

    def save_goal(self):
        if self.dev and not self.has_goal:
            messagebox.showinfo("Not supported", "This device's firmware has no trophy/dock support. Flash firmware 0.3.0 or later."); return
        D = self.d
        cols = {}
        for k in ("present", "lifted", "clean"):
            v = D[k].get().strip().upper()
            if not (len(v) == 7 and v.startswith("#") and all(ch in "0123456789ABCDEF" for ch in v[1:])):
                messagebox.showerror("Check the values", "Colours must look like #00FF40."); return
            cols[k] = v
        try:
            cnt, cel, off = int(D["count"].get()), int(D["celebrate"].get()), int(D["off"].get())
        except (tk.TclError, ValueError):
            messagebox.showerror("Check the values", "Numbers must be whole numbers."); return
        if not 1 <= cnt <= 50:
            messagebox.showerror("Check the values", "Drinks per day must be 1 to 50."); return
        self.apply({"goal": {"enabled": D["goal_on"].get(), "count": cnt, "celebrate_s": max(0, min(3600, cel))},
                    "dock": {"enabled": D["dock_on"].get(), "present": cols["present"], "lifted": cols["lifted"],
                             "level_pct": int(D["level"].get())},
                    "clean": {"color": cols["clean"], "off_dock_s": max(0, min(3600, off))}},
                   "Trophy and bottle settings saved")

    def cmd_celebrate(self):
        if self.need():
            self.w.run(self.dev.celebrate(), lambda _r: self.say("Trophy preview on the device."), self.fail)

    def cmd_goal_reset(self):
        if self.need() and messagebox.askyesno("Reset", "Set today's drink count back to 0?"):
            self.w.run(self.dev.goal_reset(), lambda _r: self.say("Today's count reset."), self.fail)

    def cmd_ack_one(self, rid):
        if self.need():
            self.w.run(self.dev.ack(rid), lambda _r: self.say(f"{REM_TITLE[rid]} acknowledged."), self.fail)

    def build_updates(self, parent):
        files = ttk.Frame(parent, style="Card.TFrame", padding=16)
        files.pack(fill="x", pady=(0, 12))
        ttk.Label(files, text="Device configuration file", style="CardTitle.TLabel").pack(anchor="w", pady=(0, 8))
        fb = ttk.Frame(files, style="Card.TFrame"); fb.pack(anchor="w")
        ttk.Button(fb, text="Send JSON file to device", command=self.load_file).pack(side="left")
        ttk.Button(fb, text="Save device config to file", command=self.save_file).pack(side="left", padx=8)
        ttk.Button(fb, text="Factory reset", command=self.factory_reset).pack(side="left", padx=(24, 0))

        card = ttk.Frame(parent, style="Card.TFrame", padding=16)
        card.pack(fill="x")
        self.u = {"check_url": tk.StringVar(value=self.upd_cfg["check_url"]),
                  "build_url": tk.StringVar(value=self.upd_cfg["build_url"]),
                  "auto": tk.BooleanVar(value=self.upd_cfg["auto_check"])}
        ttk.Label(card, text="App updates", style="CardTitle.TLabel").grid(row=0, column=0, columnspan=2, sticky="w")
        ttk.Label(card, text=f"This app: version {APP_VERSION}" + ("" if updater.is_frozen() else "  (running from Python source)"),
                  style="Hint.TLabel").grid(row=1, column=0, columnspan=2, sticky="w", pady=(2, 12))
        ttk.Label(card, text="Version check link", style="Field.TLabel").grid(row=2, column=0, sticky="w", pady=4)
        ttk.Entry(card, textvariable=self.u["check_url"], width=80).grid(row=2, column=1, sticky="ew", padx=8)
        ttk.Label(card, text="GitHub: https://api.github.com/repos/<owner>/<repo>/releases/latest   "
                             "or any link that returns {\"version\": \"1.1.0\", \"url\": \"...\"} or just 1.1.0",
                  style="Hint.TLabel", wraplength=640).grid(row=3, column=1, sticky="w", padx=8)
        ttk.Label(card, text="Build (download) link", style="Field.TLabel").grid(row=4, column=0, sticky="w", pady=(12, 4))
        ttk.Entry(card, textvariable=self.u["build_url"], width=80).grid(row=4, column=1, sticky="ew", padx=8, pady=(12, 4))
        ttk.Label(card, text="Optional. Empty = use the .exe attached to the release. {version} is replaced, e.g. "
                             "https://github.com/<owner>/<repo>/releases/download/v{version}/FROST.Aqua.exe",
                  style="Hint.TLabel", wraplength=640).grid(row=5, column=1, sticky="w", padx=8)
        ttk.Checkbutton(card, text="Check for updates when the app starts", variable=self.u["auto"]).grid(
            row=6, column=0, columnspan=2, sticky="w", pady=(12, 4))
        b = ttk.Frame(card, style="Card.TFrame"); b.grid(row=7, column=0, columnspan=2, sticky="w", pady=(10, 0))
        ttk.Button(b, text="Save", style="Accent.TButton", command=self.save_updates).pack(side="left")
        ttk.Button(b, text="Check now", command=lambda: (self.save_updates(quiet=True), self.updates.check(manual=True))).pack(side="left", padx=8)
        ttk.Button(b, text="Reset to default", command=self.reset_updates).pack(side="left")
        card.columnconfigure(1, weight=1)

    def save_updates(self, quiet=False):
        for k in ("check_url", "build_url"):
            v = self.u[k].get().strip()
            if v and not v.lower().startswith(("https://", "http://")):
                messagebox.showerror("Check the link", "Links must start with https://"); return
        self.upd_cfg = {"check_url": self.u["check_url"].get().strip(), "build_url": self.u["build_url"].get().strip(),
                        "auto_check": self.u["auto"].get()}
        try:
            updater.save_settings(self.upd_path, self.upd_cfg)
            if not quiet:
                self.say(f"Update settings saved to {self.upd_path}.")
        except OSError as e:
            self.say(f"Could not save update settings: {e}", True)

    def reset_updates(self):
        self.u["check_url"].set(updater.default_check_url(UPDATE_REPO)); self.u["build_url"].set(""); self.u["auto"].set(True)
        self.save_updates()

    def build_sound(self, parent):
        card = ttk.Frame(parent, style="Card.TFrame", padding=16)
        card.pack(fill="x")
        self.s = {"on": tk.BooleanVar(value=True), "volume": tk.IntVar(value=70), "q_on": tk.BooleanVar(value=True),
                  "q_start": tk.StringVar(value="22:00"), "q_end": tk.StringVar(value="07:00"),
                  "repeat": tk.IntVar(value=10), "ack": tk.BooleanVar(value=True)}
        S = self.s
        ttk.Label(card, text="Speaker", style="CardTitle.TLabel").grid(row=0, column=0, sticky="w", pady=(0, 8))
        self.sound_note = ttk.Label(card, text="", style="Hint.TLabel")
        self.sound_note.grid(row=0, column=1, columnspan=3, sticky="w")
        ttk.Checkbutton(card, text="Sound on", variable=S["on"]).grid(row=1, column=0, columnspan=2, sticky="w", pady=4)
        ttk.Label(card, text="Volume", style="Field.TLabel").grid(row=2, column=0, sticky="w")
        tk.Scale(card, from_=0, to=100, orient="horizontal", variable=S["volume"], length=260, bg=PANEL,
                 highlightthickness=0, troughcolor=TINT, activebackground=BLUE, bd=0).grid(row=2, column=1, columnspan=3, sticky="w")
        ttk.Label(card, text="Quiet hours", style="Field.TLabel").grid(row=3, column=0, sticky="w", pady=6)
        qf = ttk.Frame(card, style="Card.TFrame"); qf.grid(row=3, column=1, columnspan=3, sticky="w")
        ttk.Checkbutton(qf, text="no sound from", variable=S["q_on"], command=self.refresh_quiet).pack(side="left")
        self.q_start = ttk.Entry(qf, textvariable=S["q_start"], width=6); self.q_start.pack(side="left", padx=4)
        ttk.Label(qf, text="to", style="Field.TLabel").pack(side="left")
        self.q_end = ttk.Entry(qf, textvariable=S["q_end"], width=6); self.q_end.pack(side="left", padx=4)
        ttk.Label(qf, text="(LEDs still light)", style="Hint.TLabel").pack(side="left", padx=6)
        ttk.Label(card, text="While red, play again every", style="Field.TLabel").grid(row=4, column=0, sticky="w", pady=6)
        rf = ttk.Frame(card, style="Card.TFrame"); rf.grid(row=4, column=1, columnspan=3, sticky="w")
        ttk.Spinbox(rf, from_=0, to=1440, textvariable=S["repeat"], width=6).pack(side="left")
        ttk.Label(rf, text="min  (0 = only once)", style="Field.TLabel").pack(side="left", padx=6)
        ttk.Checkbutton(card, text="Happy chirp when a reminder is acknowledged", variable=S["ack"]).grid(row=5, column=0, columnspan=3, sticky="w", pady=4)
        b = ttk.Frame(card, style="Card.TFrame"); b.grid(row=6, column=0, columnspan=4, sticky="w", pady=(14, 0))
        ttk.Button(b, text="Save to device", style="Accent.TButton", command=self.save_sound).pack(side="left")
        self.refresh_quiet()

        tc = ttk.Frame(parent, style="Card.TFrame", padding=16)
        tc.pack(fill="x", pady=12)
        ttk.Label(tc, text="Try the sounds", style="CardTitle.TLabel").grid(row=0, column=0, columnspan=4, sticky="w")
        ttk.Label(tc, text="Plays on the device now, at the volume above. 'robot' is different every time.",
                  style="Hint.TLabel").grid(row=1, column=0, columnspan=4, sticky="w", pady=(2, 10))
        for i, name in enumerate(at.SOUNDS[1:]):
            ttk.Button(tc, text=f"\u25B6 {name}", width=12, command=lambda n=name: self.cmd_play(n, True)).grid(
                row=2 + i // 4, column=i % 4, sticky="w", padx=(0, 8), pady=4)
        ttk.Button(tc, text="\u25A0 Stop", width=12, command=lambda: self.cmd_play("none")).grid(
            row=4, column=0, sticky="w", pady=(8, 0))

    def refresh_quiet(self):
        st = "normal" if self.s["q_on"].get() else "disabled"
        self.q_start.configure(state=st); self.q_end.configure(state=st)

    def save_sound(self):
        if not self.has_sound and self.dev:
            messagebox.showinfo("No sound support", "This device's firmware has no sound. Flash firmware 0.2.0 or later."); return
        S = self.s
        try:
            rep_min = int(S["repeat"].get())
        except (tk.TclError, ValueError):
            messagebox.showerror("Check the values", "Repeat must be a whole number of minutes."); return
        doc = {"enabled": S["on"].get(), "volume": int(S["volume"].get()), "red_repeat_min": max(0, min(1440, rep_min)),
               "ack_sound": S["ack"].get()}
        if S["q_on"].get():
            a, b = S["q_start"].get().strip(), S["q_end"].get().strip()
            if not (at.valid_hhmm(a) and at.valid_hhmm(b)):
                messagebox.showerror("Check the values", "Quiet hours must be HH:MM, for example 22:00."); return
            doc["quiet"] = {"start": a, "end": b}
        else:
            doc["quiet"] = False
        self.apply({"sound": doc}, "Sound settings saved")

    def cmd_play(self, name, use_slider=False):
        if not self.need():
            return
        if not self.has_sound:
            self.say("This firmware has no sound. Flash 0.2.0 or later.", True); return
        vol = int(self.s["volume"].get()) if use_slider else None
        text = "Stopped." if name == "none" else f"Playing {name}."
        self.w.run(self.dev.play(name, vol), lambda _r: self.say(text), self.fail)

    def build_test(self, parent):
        card = ttk.Frame(parent, style="Card.TFrame", padding=16)
        card.pack(fill="both", expand=True)
        ttk.Label(card, text="Self test", style="CardTitle.TLabel").pack(anchor="w")
        ttk.Label(card, text="Checks replies, rejects bad configs, triggers and acknowledges each reminder, "
                             "and restores your configuration at the end.", style="Hint.TLabel", wraplength=640).pack(anchor="w", pady=(2, 10))
        b = ttk.Frame(card, style="Card.TFrame"); b.pack(anchor="w")
        self.btn_qt = ttk.Button(b, text="Run quick test (about 10 s)", style="Accent.TButton", command=lambda: self.run_test(False))
        self.btn_qt.pack(side="left")
        self.btn_ft = ttk.Button(b, text="Run full test (IR lift + 2.5 min escalation)", command=lambda: self.run_test(True))
        self.btn_ft.pack(side="left", padx=8)
        self.test_msg = ttk.Label(card, text="", style="Field.TLabel", wraplength=640)
        self.test_msg.pack(anchor="w", pady=8)
        self.tree = ttk.Treeview(card, columns=("result", "detail"), show="headings", height=16)
        self.tree.heading("result", text="Result"); self.tree.heading("detail", text="Check")
        self.tree.column("result", width=80, anchor="center", stretch=False); self.tree.column("detail", width=600)
        self.tree.tag_configure("pass", foreground=OK); self.tree.tag_configure("fail", foreground=ERR)
        self.tree.pack(fill="both", expand=True)

    # ---------- helpers
    def say(self, text, error=False):
        self.status_bar.configure(text=text, foreground=ERR if error else MUT)

    def fail(self, e):
        msg = str(e) or e.__class__.__name__
        if isinstance(e, (TimeoutError, asyncio.TimeoutError)):
            msg = "No answer from the device. Check the connection."
        self.say(msg, True)
        self.log_line(f"error: {msg}", "err")

    def log_line(self, text, tag=None):
        self.log.insert("end", f"{datetime.now():%H:%M:%S}  {text}\n", tag)
        self.log.see("end")

    def need(self):
        if not self.dev:
            messagebox.showinfo("Not connected", "Connect to a FROST Aqua first.")
            return False
        return True

    def update_swatch(self, key):
        v = self.g[key].get().strip()
        if len(v) == 7 and v.startswith("#"):
            try:
                self.swatch[key].configure(bg=v)
            except tk.TclError:
                pass

    def pick_color(self, key):
        from tkinter import colorchooser
        c = colorchooser.askcolor(color=self.g[key].get() or "#FFFFFF", title=f"{key} colour")
        if c and c[1]:
            self.g[key].set(c[1].upper())

    def set_connected(self, on):
        st = "normal" if on else "disabled"
        for b in self.side_btns + [self.btn_qt, self.btn_ft, self.btn_disc]:
            b.configure(state=st)
        self.btn_connect.configure(state="disabled" if on else "normal")
        if not on:
            self.conn_lbl.configure(text="Not connected")
            for i in range(4):
                self.preview.set_led(i, "off", "#000000")

    # ---------- connection
    def refresh_ports(self):
        try:
            from serial.tools import list_ports
            ports = [f"{p.device}  ({p.description})" for p in list_ports.comports()]
        except ImportError:
            ports = []
        self.target_box.configure(values=[f"BLE  {n}  {a}" for n, a in self.ble_found] + ports)
        if ports and not self.target.get():
            pick = next((p for p in ports if p.startswith("COM8")), ports[0])
            self.target.set(pick)
        self.say(f"Found {len(ports)} serial port(s).")

    def scan(self):
        self.say("Scanning for FROST Aqua over Bluetooth...")

        def done(found):
            self.ble_found = [(name, d.address) for d, name, rssi in found]
            self.refresh_ports()
            if self.ble_found:
                self.target.set(f"BLE  {self.ble_found[0][0]}  {self.ble_found[0][1]}")
            self.say(f"Found {len(found)} FROST Aqua device(s) over Bluetooth.")
        self.w.run(at.BleTransport.scan(), done, self.fail)

    def connect(self):
        t = self.target.get().strip()
        if not t:
            messagebox.showinfo("Choose a device", "Pick a COM port or scan for Bluetooth first."); return
        if t.startswith("BLE"):
            self.transport = at.BleTransport(t.split()[-1])
        else:
            self.transport = at.SerialTransport(t.split()[0])
        self.say(f"Connecting to {t}...")
        self.btn_connect.configure(state="disabled")

        async def go():
            name = await self.transport.open()
            dev = at.Aqua(self.transport)
            await asyncio.sleep(0.5)
            await dev.set_time()
            return name, dev

        def done(res):
            name, dev = res
            self.dev = dev
            self.transport.listeners.append(self.on_message)
            self.conn_lbl.configure(text=f"Connected: {name}")
            self.set_connected(True)
            self.say("Connected. Clock set from this PC.")
            self.refresh_all()
            self.poll()

        def failed(e):
            self.transport = None
            self.btn_connect.configure(state="normal")
            self.fail(e)
        self.w.run(go(), done, failed)

    def disconnect(self):
        if self.poll_job:
            self.root.after_cancel(self.poll_job); self.poll_job = None
        if self.transport:
            self.w.run(self.transport.close())
        self.transport = self.dev = None
        self.set_connected(False)
        self.say("Disconnected.")

    def on_message(self, line, msg):
        # called on the asyncio thread
        self.root.after(0, self._on_message, line, msg)

    def _on_message(self, line, msg):
        self.log_line(line)
        if msg and msg.get("schema") == "frost-aqua-status/1":
            self.show_status(msg)

    def poll(self):
        if not self.dev:
            return
        self.w.run(self.dev.status(), None, lambda e: None)
        self.poll_job = self.root.after(3000, self.poll)

    # ---------- data -> view
    def refresh_all(self):
        if not self.need():
            return
        self.w.run(self.dev.config(), self.show_config, self.fail)
        self.w.run(self.dev.status(), None, self.fail)

    def show_config(self, c):
        self.config = c
        if "led_map" in c:
            for v, p in zip(self.lm, c["led_map"]):
                v.set(str(p + 1))
            self.lm_note.configure(text="")
        else:
            self.lm_note.configure(text="This firmware has no LED order setting (needs 0.3.1 or later).")
        self.has_goal = "goal" in c
        if self.has_goal:
            D = self.d
            D["goal_on"].set(c["goal"]["enabled"]); D["count"].set(c["goal"]["count"]); D["celebrate"].set(c["goal"]["celebrate_s"])
            D["dock_on"].set(c["dock"]["enabled"]); D["present"].set(c["dock"]["present"]); D["lifted"].set(c["dock"]["lifted"])
            D["level"].set(c["dock"]["level_pct"]); D["clean"].set(c["clean"]["color"]); D["off"].set(c["clean"]["off_dock_s"])
            self.goal_note.configure(text="")
            dr = next((r for r in c["reminders"] if r["id"] == "drink"), None)
            if dr and dr["mode"] == "interval" and dr.get("window") and dr.get("interval_min"):
                a, b = (int(x[:2]) * 60 + int(x[3:]) for x in (dr["window"]["start"], dr["window"]["end"]))
                n = ((b - a) % 1440) // dr["interval_min"]
                self.goal_hint.configure(text=f"(your drink schedule gives about {n} a day)")
            else:
                self.goal_hint.configure(text="")
        else:
            self.goal_note.configure(text="Needs firmware 0.3.0 or later.")
        for ed in self.editors.values():
            ed.refresh()
        sd = c.get("sound")
        self.has_sound = bool(sd)
        if sd:
            S = self.s
            S["on"].set(sd["enabled"]); S["volume"].set(sd["volume"]); S["repeat"].set(sd["red_repeat_min"])
            S["ack"].set(sd["ack_sound"]); S["q_on"].set(bool(sd.get("quiet")))
            if sd.get("quiet"):
                S["q_start"].set(sd["quiet"]["start"]); S["q_end"].set(sd["quiet"]["end"])
            self.refresh_quiet()
            self.sound_note.configure(text="")
        else:
            self.sound_note.configure(text="This firmware has no sound support (needs 0.2.0 or later).")
        for r in c["reminders"]:
            if r["id"] in self.editors:
                self.editors[r["id"]].load(r)
        self.g["brightness"].set(c["brightness"])
        for k in ("green", "yellow", "red"):
            self.g[k].set(c["colors"][k])
        a = c["ack"]
        self.g["edge"].set(a["edge"]); self.g["clears"].set(a["clears"])
        self.g["low"].set(a["ir_active_low"]); self.g["debounce"].set(a["debounce_ms"])

    def show_status(self, s):
        self.info["bottle"].configure(text="present" if s.get("bottle_present") else "lifted")
        self.info["clock"].configure(text=datetime.fromtimestamp(s["time"]).strftime("%H:%M:%S") if s.get("clock_set") else "not set")
        self.info["fw"].configure(text=s.get("fw", "-"))
        self.info["up"].configure(text=f"{s.get('uptime_s', 0)} s")
        leds = {}
        colors = (self.config or {}).get("colors", {"green": "#00FF40", "yellow": "#FFB000", "red": "#FF1000"})
        for r in s.get("reminders", []):
            rid, st = r["id"], r["state"]
            extra = f" for {r['active_s']} s" if "active_s" in r else (f", next in {r['next_in_s'] // 60} min" if "next_in_s" in r else "")
            shown = "due (purple)" if rid == "clean" and self.has_goal and st == "green" else {'off': 'idle'}.get(st, st)
            self.rem_rows.get(rid, ttk.Label()).configure(text=f"{shown}{extra}")
            if rid in self.editors:
                self.editors[rid].show_state(st)
            cfg = next((x for x in (self.config or {}).get("reminders", []) if x["id"] == rid), None)
            led = cfg["led"] if cfg else {"drink": 0, "bell": 1, "clean": 2}[rid]
            if rid == "clean" and self.has_goal:
                cc = self.config.get("clean", {})
                if st == "green":
                    leds[led] = ("blink", cc.get("color", "#A000FF"))
                elif self.config["dock"]["enabled"]:
                    dk = self.config["dock"]
                    leds[led] = ("dim", dk["present"] if s.get("bottle_present") else dk["lifted"])
            elif st in ("green", "yellow", "red"):
                leds[led] = (st, colors[st])
        gl = s.get("goal")
        if gl:
            self.info["goal"].configure(text=f"{gl['today']} of {gl['target']}" + ("  \U0001F3C6" if gl["reached"] else ""))
            if gl["reached"] and self.config and self.config.get("goal", {}).get("enabled", True):
                leds[self.config["goal"]["led"]] = ("rainbow" if gl.get("celebrating") else "rainbow_slow", "#FFFFFF")
        else:
            self.info["goal"].configure(text="-")
        for i in range(4):
            self.preview.set_led(i, *leds.get(i, ("off", "#000000")))

    # ---------- commands
    def apply(self, doc, ok_text):
        if not self.need():
            return

        def done(_r):
            self.say(ok_text + ".")
            self.refresh_all()
        self.w.run(self.dev.apply(doc), done, self.fail)

    def save_general(self):
        g = self.g
        cols = {}
        for k in ("green", "yellow", "red"):
            v = g[k].get().strip().upper()
            if not (len(v) == 7 and v.startswith("#") and all(ch in "0123456789ABCDEF" for ch in v[1:])):
                messagebox.showerror("Check the values", f"{k} must be a colour like #00FF40."); return
            cols[k] = v
        try:
            deb = int(g["debounce"].get())
        except (tk.TclError, ValueError):
            messagebox.showerror("Check the values", "Debounce must be a whole number."); return
        self.apply({"brightness": int(g["brightness"].get()), "colors": cols,
                    "ack": {"edge": g["edge"].get(), "ir_active_low": g["low"].get(),
                            "debounce_ms": max(10, min(2000, deb)), "clears": g["clears"].get()}},
                   "LED and acknowledge settings saved")

    def save_led_map(self):
        try:
            m = [int(v.get()) - 1 for v in self.lm]
        except ValueError:
            return
        if sorted(m) != [0, 1, 2, 3]:
            messagebox.showerror("Check the LED order", "Each LED number 1-4 must be used exactly once."); return
        if self.config is not None and "led_map" not in self.config:
            messagebox.showinfo("Not supported", "This firmware has no LED order setting. Flash firmware 0.3.1 or later."); return
        self.apply({"led_map": m}, "LED order saved")

    def cmd_identify(self, n):
        if not self.need():
            return
        if self.config is not None and "led_map" not in self.config:
            self.say("This firmware has no Flash command. Flash firmware 0.3.1 or later.", True); return
        name = ["Drop", "Bell", "Bottle", "Trophy"][n]
        self.w.run(self.dev.identify(n), lambda _r: self.say(f"{name} LED flashing white for 3 s."), self.fail)

    def cmd_trigger(self, rid):
        if self.need():
            self.w.run(self.dev.trigger(rid), lambda _r: self.say(f"{REM_TITLE[rid]} triggered."), self.fail)

    def cmd_ack(self):
        if self.need():
            self.w.run(self.dev.ack(), lambda _r: self.say("Acknowledged."), self.fail)

    def cmd_time(self):
        if self.need():
            self.w.run(self.dev.set_time(), lambda _r: self.say("Clock set from this PC."), self.fail)

    def send_raw(self):
        if not self.need():
            return
        text = self.raw.get().strip()
        try:
            obj = json.loads(text)
        except json.JSONDecodeError as e:
            self.say(f"Not valid JSON: {e}", True); return
        self.log_line(">> " + text, "tx")
        self.w.run(self.transport.send(obj), lambda _r: self.say("Sent."), self.fail)

    def load_file(self):
        if not self.need():
            return
        path = filedialog.askopenfilename(filetypes=[("JSON", "*.json"), ("All files", "*.*")])
        if not path:
            return
        try:
            with open(path, encoding="utf-8") as f:
                cfg = json.load(f)
        except (OSError, json.JSONDecodeError) as e:
            messagebox.showerror("Could not read the file", str(e)); return
        cfg.pop("time", None)

        async def go():
            await self.dev.apply(cfg)
            await self.dev.set_time()
        self.w.run(go(), lambda _r: (self.say(f"Sent {path}."), self.refresh_all()), self.fail)

    def save_file(self):
        if not self.need():
            return
        path = filedialog.asksaveasfilename(defaultextension=".json", initialfile="aqua-config.json")
        if not path:
            return

        def done(c):
            with open(path, "w", encoding="utf-8") as f:
                json.dump(c, f, indent=2)
            self.say(f"Saved to {path}.")
        self.w.run(self.dev.config(), done, self.fail)

    def factory_reset(self):
        if not self.need():
            return
        if not messagebox.askyesno("Factory reset", "Erase the saved configuration on the device and restart it?"):
            return

        def done(_r):
            self.say("Reset. The device is restarting.")
            if isinstance(self.transport, at.BleTransport):
                self.disconnect()
        self.w.run(self.dev.factory_reset(), done, self.fail)

    def run_test(self, full):
        if not self.need():
            return
        self.tree.delete(*self.tree.get_children())
        self.btn_qt.configure(state="disabled"); self.btn_ft.configure(state="disabled")
        self.test_msg.configure(text="Running...", foreground=MUT)
        if self.poll_job:
            self.root.after_cancel(self.poll_job); self.poll_job = None

        def on_result(name, ok, detail):
            self.root.after(0, lambda: self.tree.insert("", "end", values=("PASS" if ok else "FAIL", name + (f"   ({detail})" if detail else "")),
                                                        tags=("pass" if ok else "fail",)))

        def on_info(text):
            self.root.after(0, lambda: self.test_msg.configure(text=text, foreground=BLUE_DEEP))

        def done(ok):
            rows = [self.tree.item(i)["values"][0] for i in self.tree.get_children()]
            self.test_msg.configure(text=f"{rows.count('PASS')} of {len(rows)} checks passed.", foreground=OK if ok else ERR)
            self.btn_qt.configure(state="normal"); self.btn_ft.configure(state="normal")
            self.refresh_all(); self.poll()

        def failed(e):
            self.btn_qt.configure(state="normal"); self.btn_ft.configure(state="normal")
            self.fail(e); self.poll()
        self.w.run(at.run_test(self.dev, with_escalation=full, with_ir=full, on_result=on_result, on_info=on_info,
                               interactive=False), done, failed)


# ------------------------------------------------------------------ self update
class Updates:
    def __init__(self, app):
        self.app, self.root = app, app.root
        self.busy = False

    def check(self, manual=False):
        if self.busy:
            return
        cfg = self.app.upd_cfg
        if not manual and not cfg.get("auto_check", True):
            return
        self.busy = True
        if manual:
            self.app.say("Checking GitHub for a new version...")

        def work():
            try:
                res, err = updater.check(cfg["check_url"].strip(), cfg["build_url"].strip(), APP_VERSION), None
            except Exception as e:   # network down, repo not set, rate limit...
                res, err = None, e
            self.root.after(0, lambda: self.result(res, err, manual))
        threading.Thread(target=work, daemon=True).start()

    def result(self, rel, err, manual):
        self.busy = False
        if err:
            if manual:
                self.app.say(f"Update check failed: {err}", True)
            return
        if not rel:
            if manual:
                self.app.say(f"You have the latest version ({APP_VERSION}).")
            return
        notes = f"\n\nWhat's new:\n{rel['notes'][:600]}" if rel["notes"] else ""
        if not updater.is_frozen() or not rel["url"]:
            if messagebox.askyesno("Update available",
                                   f"FROST Aqua {rel['version']} is available (you have {APP_VERSION}).{notes}\n\n"
                                   "You are running the Python source, so pull the new code from GitHub. Open the release page?"):
                import webbrowser
                webbrowser.open(rel["page"])
            return
        if messagebox.askyesno("Update available",
                               f"FROST Aqua {rel['version']} is available (you have {APP_VERSION}).{notes}\n\n"
                               "Download and install it now? The app will close and open again."):
            self.install(rel)

    def install(self, rel):
        self.busy = True
        self.app.say(f"Downloading {rel['version']}...")

        def prog(f):
            self.root.after(0, lambda: self.app.say(f"Downloading {rel['version']}... {int(f * 100)} %"))

        def work():
            try:
                path, err = updater.download(rel["url"], rel["size"], prog), None
            except Exception as e:
                path, err = None, e
            self.root.after(0, lambda: self.finish(path, err))
        threading.Thread(target=work, daemon=True).start()

    def finish(self, path, err):
        self.busy = False
        if err:
            self.app.say(f"Update failed: {err}", True)
            messagebox.showerror("Update failed", str(err)); return
        self.app.say("Installing update, the app will restart...")
        try:
            self.app.disconnect()
        except Exception:
            pass
        updater.install_and_restart(path)
        self.root.destroy()
        os._exit(0)


def main():
    root = tk.Tk()
    try:
        root.tk.call("tk", "scaling", 1.2)
    except tk.TclError:
        pass
    app = App(root)
    root.title(f"FROST Aqua {APP_VERSION}")
    app.updates = Updates(app)
    upd = ttk.Button(app.top_bar, text="Check for updates", command=lambda: app.updates.check(manual=True))
    upd.pack(side="right", padx=6)
    root.after(2500, app.updates.check)          # quiet check on start
    root.protocol("WM_DELETE_WINDOW", lambda: (app.disconnect(), root.destroy()))
    root.mainloop()


if __name__ == "__main__":
    main()
