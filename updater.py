"""
FROST Aqua app self-update from GitHub Releases.

The release workflow (.github/workflows/release.yml) builds "FROST Aqua.exe"
for every tag like v1.2.0 and attaches it to a GitHub Release. The app asks
GitHub for the latest release; if its version is newer, it downloads the .exe,
swaps it in after the app closes, and starts the new one.

Standard library only. The repository must be public (GitHub's API does not
show releases of a private repository without a token).
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import urllib.request

API = "https://api.github.com/repos/{repo}/releases/latest"
UA = {"User-Agent": "frost-aqua-app", "Accept": "application/vnd.github+json"}


def parse_version(v):
    """'v1.2.10' -> (1, 2, 10). Unparseable -> (0,)."""
    nums = re.findall(r"\d+", v or "")
    return tuple(int(n) for n in nums[:3]) or (0,)


def is_frozen():
    """True when running as the PyInstaller .exe (only then can it replace itself)."""
    return getattr(sys, "frozen", False)


def default_check_url(repo):
    return API.format(repo=repo) if repo and "/" in repo and not repo.startswith("OWNER/") else ""


def check(check_url, build_url, current, timeout=6):
    """Ask check_url for the latest version. Returns None if up to date,
    else dict(version, notes, url, size, page).

    check_url can return any of:
      - a GitHub release (https://api.github.com/repos/<owner>/<repo>/releases/latest)
      - a small JSON file: {"version": "1.1.0", "url": "<exe link>", "notes": "..."}
      - plain text holding just the version, e.g. 1.1.0
    build_url, if set, is the .exe download link and wins over any link found above.
    """
    if not check_url:
        raise RuntimeError("Version check link is not set (Settings tab).")
    req = urllib.request.Request(check_url, headers=UA)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        text = r.read().decode("utf-8", "replace").strip()
    try:
        data = json.loads(text)
    except ValueError:
        data = text
    url, size, notes, page = None, 0, "", None
    if isinstance(data, dict) and "tag_name" in data:            # GitHub release
        latest = data["tag_name"]
        exe = next((a for a in data.get("assets", []) if a["name"].lower().endswith(".exe")), None)
        if exe:
            url, size = exe["browser_download_url"], exe["size"]
        notes, page = (data.get("body") or "").strip(), data.get("html_url")
    elif isinstance(data, dict) and "version" in data:           # own manifest
        latest, url = str(data["version"]), data.get("url")
        notes, page = str(data.get("notes", "")).strip(), data.get("page")
    elif isinstance(data, (str, int, float)) and re.search(r"\d", str(data)):   # plain version text
        latest = str(data)
    else:
        raise RuntimeError("The version check link did not return a version.")
    if parse_version(latest) <= parse_version(current):
        return None
    if build_url:
        url, size = build_url.replace("{version}", latest.lstrip("v")), 0
    return {"version": latest.lstrip("v"), "notes": notes, "url": url, "size": size, "page": page or url}


def load_settings(path, defaults):
    try:
        with open(path, encoding="utf-8") as f:
            return {**defaults, **json.load(f)}
    except (OSError, ValueError):
        return dict(defaults)


def save_settings(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2)


def settings_path():
    base = os.environ.get("APPDATA") or os.path.expanduser("~/.config")
    return os.path.join(base, "FROST Aqua", "settings.json")


def download(url, size=0, progress=None):
    """Download the new .exe next to the temp folder; progress(fraction) is called while it runs."""
    fd, path = tempfile.mkstemp(prefix="frost-aqua-", suffix=".exe")
    req = urllib.request.Request(url, headers={"User-Agent": UA["User-Agent"]})
    got = 0
    with urllib.request.urlopen(req, timeout=30) as r, os.fdopen(fd, "wb") as f:
        total = int(r.headers.get("Content-Length") or size or 0)
        while True:
            chunk = r.read(65536)
            if not chunk:
                break
            f.write(chunk)
            got += len(chunk)
            if progress and total:
                progress(got / total)
    if size and got != size:
        os.remove(path)
        raise RuntimeError(f"Download incomplete ({got} of {size} bytes).")
    with open(path, "rb") as f:
        if f.read(2) != b"MZ":
            os.remove(path)
            raise RuntimeError("Downloaded file is not a Windows program.")
    return path


def install_and_restart(new_exe):
    """Windows: a hidden batch file waits for this app to exit, copies the new .exe over the old one
    and starts it. The caller must exit the app right after this returns.
    Log: %TEMP%\\frost-aqua-update.log"""
    target = sys.executable
    pids = [os.getpid()]
    if getattr(sys, "_MEIPASS", None) and hasattr(os, "getppid"):
        pids.append(os.getppid())   # PyInstaller one-file: the bootloader parent keeps the .exe open
    tmp = tempfile.gettempdir()
    bat = os.path.join(tmp, "frost-aqua-update.bat")
    log = os.path.join(tmp, "frost-aqua-update.log")
    # 'ping' is used as the delay because 'timeout' fails without a console window
    waits = "\n".join(f':wait{i}\r\ntasklist /FI "PID eq {p}" 2>nul | find "{p}" >nul && (ping -n 2 127.0.0.1 >nul & goto wait{i})'
                      for i, p in enumerate(pids))
    script = f"""@echo off
echo %date% %time% update from "{new_exe}" to "{target}" > "{log}"
{waits}
echo app closed >> "{log}"
set n=0
:retry
copy /y "{new_exe}" "{target}" >nul 2>>"{log}" && goto ok
set /a n+=1
echo copy failed %n% >> "{log}"
if %n% lss 30 (ping -n 2 127.0.0.1 >nul & goto retry)
echo could not replace the old file, starting the new version from the temp folder >> "{log}"
start "" "{new_exe}"
goto end
:ok
del "{new_exe}" >nul 2>&1
echo updated, starting >> "{log}"
start "" "{target}"
:end
(goto) 2>nul & del "%~f0"
"""
    with open(bat, "w", encoding="mbcs" if os.name == "nt" else "utf-8", newline="\r\n") as f:
        f.write(script.replace("\r\n", "\n"))
    # The restarted .exe must not inherit this PyInstaller instance's environment, or it tries to load
    # python3xx.dll from this instance's _MEI temp folder, which is deleted when this app exits.
    mei = getattr(sys, "_MEIPASS", None)
    env = {}
    for k, v in os.environ.items():
        if k.startswith(("_PYI_", "_MEI")):
            continue
        if mei and mei in v:
            if k.upper() != "PATH":
                continue                       # e.g. TCL_LIBRARY / TK_LIBRARY pointing into _MEI
            v = os.pathsep.join(p for p in v.split(os.pathsep) if mei not in p)
        env[k] = v
    env["PYINSTALLER_RESET_ENVIRONMENT"] = "1"
    flags = 0x08000000 | 0x00000200  # CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP
    subprocess.Popen(["cmd", "/c", bat], creationflags=flags, close_fds=True, cwd=tmp, env=env)
