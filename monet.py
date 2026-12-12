"""Android dynamic color roles. All device queries are read-only and need no su."""
import json
import re
import subprocess

from adb_bridge import NO_WINDOW

# Role, Android 12–13 palette, light/dark shade, offline light/dark values.
# Older devices only expose discrete shades, so surface levels are approximate.
ROLES = {
    "primary":              ("accent1", 600, 200, "#6750A4", "#D0BCFF"),
    "on_primary":           ("accent1", 0, 800, "#FFFFFF", "#381E72"),
    "primary_container":    ("accent1", 100, 700, "#EADDFF", "#4F378B"),
    "on_primary_container": ("accent1", 900, 100, "#21005D", "#EADDFF"),
    "secondary":            ("accent2", 600, 200, "#625B71", "#CCC2DC"),
    "secondary_container":  ("accent2", 100, 700, "#E8DEF8", "#4A4458"),
    "on_secondary_container": ("accent2", 900, 100, "#1D192B", "#E8DEF8"),
    "tertiary":             ("accent3", 600, 200, "#7D5260", "#EFB8C8"),
    "tertiary_container":   ("accent3", 100, 700, "#FFD8E4", "#633B48"),
    "on_tertiary_container": ("accent3", 900, 100, "#31111D", "#FFD8E4"),
    "surface":              ("neutral1", 10, 900, "#FFFBFE", "#141218"),
    "on_surface":           ("neutral1", 900, 100, "#1D1B20", "#E6E0E9"),
    "surface_container":    ("neutral1", 50, 900, "#F3EDF7", "#211F26"),
    "surface_container_high": ("neutral1", 100, 800, "#ECE6F0", "#2B2930"),
    "on_surface_variant":   ("neutral2", 700, 200, "#49454F", "#CAC4D0"),
    "outline_variant":      ("neutral2", 200, 700, "#CAC4D0", "#49454F"),
    "error":                (None, 0, 0, "#B3261E", "#F2B8B5"),
}
MODES = ("light", "dark")


def defaults():
    return {mode: {name: row[i + 3] for name, row in ROLES.items()}
            for i, mode in enumerate(MODES)}


def load_cache(path):
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        if all(isinstance(data[m], dict) and all(
                re.fullmatch(r"#[0-9a-fA-F]{6}", data[m][k]) for k in ROLES)
               for m in MODES):
            return data
    except (OSError, ValueError, TypeError, KeyError):
        pass
    return defaults()


def read_scheme(adb, serial):
    def shell(command):
        return subprocess.check_output(
            [adb, "-s", serial, "shell", command], timeout=15,
            creationflags=NO_WINDOW, encoding="utf-8", errors="replace",
            stderr=subprocess.DEVNULL).strip()

    sdk = int(shell("getprop ro.build.version.sdk"))
    if sdk < 31:
        raise ValueError("Android 12 以下无系统动态色")

    for modern in ([True, False] if sdk >= 34 else [False]):
        keys = {}
        for i, mode in enumerate(MODES):
            for role, (family, light, dark, *_) in ROLES.items():
                if modern:
                    keys[mode, role] = f"{role}_{mode}"
                elif family:
                    keys[mode, role] = f"{family}_{(light, dark)[i]}"
        # Batch all lookups into one ADB round trip. Keep keys with their values
        # so a missing resource cannot shift subsequent roles.
        names = " ".join(sorted(set(keys.values())))
        raw = shell(f'for k in {names}; do '
                    'v=$(cmd overlay lookup android android:color/system_$k 2>/dev/null); '
                    'echo "$k=$v"; done')
        colors = dict(re.findall(r"^([a-z0-9_]+)=#(?:[a-fA-F0-9]{2})?([a-fA-F0-9]{6})$",
                                 raw, re.MULTILINE))
        if all(k in colors for k in keys.values()):
            result = defaults()
            for (mode, role), key in keys.items():
                result[mode][role] = "#" + colors[key]
            return result
    raise ValueError("系统色板不完整")
