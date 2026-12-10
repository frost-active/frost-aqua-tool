# FROST Aqua tool

Desktop app (Windows, Tkinter) and command-line tool to configure and test the FROST Aqua reminder device (ESP32-C3) over USB serial or Bluetooth LE.

**Download:** [latest release](https://github.com/frost-active/frost-aqua-tool/releases/latest) → `FROST.Aqua.exe`. The app updates itself when a newer release is published.

![FROST Aqua app](docs/screenshot.png)

## Setup (Windows, once)

```
python -m pip install -r requirements.txt
```

## Run

```
python aqua_tool.py                    # scans Bluetooth, or choose a COM port
python aqua_tool.py --serial COM8      # USB cable
python aqua_tool.py --ble "FROST Aqua-1A2B"
python aqua_tool.py --serial COM8 --test        # quick self test, then exit
python aqua_tool.py --serial COM8 --full-test   # adds the IR lift test and the 2.5 min green > yellow > red test
```

On connect it sets the device clock from the PC and shows the status.

## Desktop app (Tkinter)

```
python aqua_app.py
```

Keep `aqua_app.py` next to `aqua_tool.py`. Tkinter comes with the python.org Windows installer.

1. Pick a COM port (COM8 is chosen if present), or press **Scan BLE** and pick the Aqua. Press **Connect**. The PC clock is sent to the device.
2. **Reminders** tab: edit each reminder (enabled, label, repeat interval with optional time window, or daily times, yellow/red delays, LED). Press **Save to device**, or **Trigger now** to try it.
3. **LEDs and acknowledge** tab: brightness, the three colours, IR edge, what one acknowledge clears, sensor polarity, debounce. LED order (which LED on the chain is each symbol, with Flash buttons).
4. **Test** tab: quick test (about 10 s) or full test (needs you to lift the bottle, about 2.5 min).
5. **Trophy and bottle** tab: daily drink goal for the trophy (with Preview and Reset count), dock colours for the bottle LED, the purple clean colour and how long the bottle must be off the dock to count as cleaned.
6. **Sound** tab: sound on/off, volume, quiet hours, repeat while red, acknowledge chirp, and a button for every sound. Each reminder also has its own sound and a Play button.
7. **Log** tab: every JSON line from the device, and a box to send raw JSON.
8. **Settings** tab: send/save a JSON config file, factory reset, and the app update links.

The left panel shows a live copy of the four LEDs and each reminder's state, refreshed every 3 s.
Only one program can use COM8 at a time, so close the IDF monitor first.

## Menu

| # | Does |
|---|---|
| 1, 2 | Show status (state of each reminder, acks, bottle present) and config |
| 3 | Set the clock from this PC |
| 4, 5, 6 | Edit drink water, clean bottle, custom (bell): on/off, label, interval or daily times, active hours, yellow and red delays, LED |
| 7 | Brightness, the three colours, which IR edge acknowledges, sensor polarity, debounce, clear all or oldest |
| 8, 9 | Trigger a reminder now, acknowledge (same as lifting the bottle) |
| 10 | Watch live status messages |
| 11, 12 | Send a config JSON file (e.g. example-config.json), save the current config to a file |
| 13, 14 | Quick self test, full test |
| 15 | Show raw JSON traffic |
| 16 | Factory reset |

## Self test

The test checks: status and config replies, clock set, rejection of bad configs and commands, partial updates,
trigger to green and acknowledge to off for all 3 reminders, "clear all" and "clear oldest", disabled reminders,
and that the original configuration is restored at the end. The full test also asks you to lift the bottle,
and waits for green to turn yellow after 1 min and red after 2 min. The test prints PASS or FAIL for each check.

Close the serial monitor in VS Code before using `--serial`, because only one program can open the COM port.

## Automatic updates (GitHub)

The app checks for a newer version when it starts (and with **Check for updates** in the top bar). If there is one, it asks, downloads the new `FROST Aqua.exe`, closes, swaps the file and opens again.

**Set up once**

1. Make a **public** GitHub repository and put these files in it: `aqua_app.py`, `aqua_tool.py`, `updater.py`, `requirements.txt`, `example-config.json`, `README.md` and the folder `.github/workflows/release.yml`.
2. Release a version: on GitHub open **Releases → Draft a new release**, type a new tag such as `v1.0.1`, add notes, and press **Publish release**. GitHub Actions builds `FROST Aqua.exe` on Windows and attaches it to a Release (Actions tab shows progress, about 3 to 5 minutes). The build writes the version number and your repository name into the app.
3. Give the first exe from that Release to users. From then on, every new tag updates them automatically.

**Links (Settings tab, configurable)**

- *Version check link*: default `https://api.github.com/repos/<owner>/<repo>/releases/latest`. It can also be any link that returns `{"version": "1.1.0", "url": "<exe link>", "notes": "..."}` or plain text `1.1.0`.
- *Build (download) link*: optional. Empty uses the `.exe` attached to the GitHub Release. `{version}` is replaced by the new version number.
- Saved on the PC in `%APPDATA%\FROST Aqua\settings.json`.

Running from the Python source (not the exe), the app only tells you a new version exists and opens the release page.
