"""Extract the THX preset blobs embedded in the THX Spatial web app's JavaScript.

The app (apps.razer.com/sophie) ships presets as `Name:{data:[...],filesize:N}`
where data is a serialized dysonics...headphones.Settings message written as
signed bytes. This decodes each one with the schema from RZTHXHPAPO.dll and
writes them to research/presets/ as .pb (raw) and .txt (readable).

Usage: extract_thx_presets.py <main.js>
"""
import json
import re
import sys
from pathlib import Path

from google.protobuf import text_format

from dump_thx_settings import settings_class

PRESET = re.compile(r'([A-Za-z0-9_]+):\{data:\[([-0-9,]+)\],filesize:(\d+)\}')


EQ_PRESET = re.compile(
    r'\{id:(\d+),name:"(TEXT_\w+)",img:"[^"]*",class:"(\w+)",isDefault:!0,'
    r'FREQUENCY_BANDS:\[((?:\{index:\d+,level:-?[\d.]+\},?)+)\],'
    r'bassBoost:\{value:(\d+),isEnabled:!([01])\},'
    r'soundNormalization:\{value:(\d+),isEnabled:!([01])\},'
    r'voiceClarity:\{value:(\d+),isEnabled:!([01])\}\}')


def eq_presets(js):
    """Built-in EQ presets (Default/Game/Movie/Music) as plain dicts.

    `!0` is true and `!1` is false in the minified source.
    """
    presets = []
    for m in EQ_PRESET.finditer(js):
        levels = [float(v) for v in re.findall(r'level:(-?[\d.]+)', m.group(4))]
        on = lambda flag: flag == "0"  # noqa: E731
        presets.append({
            "id": int(m.group(1)), "name": m.group(3), "eq_db": levels,
            "bass_boost": {"value": int(m.group(5)), "enabled": on(m.group(6))},
            "normalization": {"value": int(m.group(7)), "enabled": on(m.group(8))},
            "vocal_clarity": {"value": int(m.group(9)), "enabled": on(m.group(10))},
        })
    return presets


GAME_MAP = re.compile(r'_o=\{((?:"[^"]+":\{[^}]*\},?)+)\}')
GAME_ENTRY = re.compile(r'"([^"]+)":\{([^}]*)\}')


def game_table(js):
    """The THX app's game list: executable name -> (game name, IMM preset, COM preset).

    The app matches a stream's executable file name against these keys
    exactly (case-sensitive) to offer the game's modes.
    """
    m = GAME_MAP.search(js)
    games = {}
    for exe, body in GAME_ENTRY.findall(m.group(1)) if m else []:
        f = dict(re.findall(r'(\w+):"([^"]*)"', body))
        games[exe] = (f.get("name", exe), f.get("IMM", ""), f.get("COM", ""))
    return games


def main():
    js = Path(sys.argv[1]).read_text(encoding="utf-8")
    out = Path(__file__).resolve().parent.parent / "research" / "presets"
    out.mkdir(parents=True, exist_ok=True)
    eqs = eq_presets(js)
    (out / "eq_presets.json").write_text(json.dumps(eqs, indent=2))
    for p in eqs:
        print(f"EQ {p['name']:8} {p['eq_db']}")
    games = game_table(js)
    # exe|game name|IMM preset|COM preset, read by the openTHX engine.
    lines = [f"{e}|{n}|{i}|{c}\n" for e, (n, i, c) in games.items()]
    (out / "games.txt").write_text("".join(lines), encoding="utf-8")
    print(f"{len(games)} game executables")
    Settings = settings_class()
    for m in PRESET.finditer(js):
        name, size = m.group(1), int(m.group(3))
        data = bytes(int(v) & 0xFF for v in m.group(2).split(","))
        if len(data) != size:
            print(f"{name}: size mismatch {len(data)} != {size}")
            continue
        msg = Settings.FromString(data)
        (out / f"{name}.pb").write_bytes(data)
        (out / f"{name}.txt").write_text(text_format.MessageToString(msg))
        env = msg.environment
        print(f"{name:32} preset={Settings.Preset.Name(msg.preset):7} "
              f"room={type(env).RoomType.Name(env.room_type):11} "
              f"reverb={msg.post_processor.reverb_level:.2f} "
              f"upmix={msg.pre_processor.surround_upmix_enabled}")


if __name__ == "__main__":
    main()
