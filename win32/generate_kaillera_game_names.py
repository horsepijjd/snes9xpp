"""Generate the cartridge title lookup from both No-Intro XML DATs."""
from pathlib import Path
import argparse
import re
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent
OUTPUT = ROOT / "win32" / "kaillera_game_names.cpp"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--check", action="store_true", help="check the generated table without modifying it")
args = parser.parse_args()
systems = ("Satellaview", "Super Nintendo Entertainment System")
entries = {}
fallback = {}
for system in systems:
    sources = list((ROOT / "data").glob(f"Nintendo - {system} (*).dat"))
    if len(sources) != 1:
        raise ValueError(f"Expected one No-Intro DAT for {system}, found {len(sources)}")
    source = sources[0]
    games = ET.parse(source).findall("game")
    if not games:
        raise ValueError(f"No games in {source}")
    for game in games:
        name = game.attrib["name"]
        for rom in game.findall("rom"):
            if rom.get("status") == "nodump":
                continue
            digest = rom.get("sha256", "").lower()
            if digest:
                if not re.fullmatch("[0-9a-f]{64}", digest):
                    raise ValueError(f"Invalid SHA-256 for {name}")
                previous = entries.setdefault(digest, name)
            else:
                key = (int(rom.attrib["size"]), int(rom.attrib["crc"], 16))
                previous = fallback.setdefault(key, name)
            if previous != name:
                raise ValueError(f"Conflicting titles {previous} and {name}")


def cpp_string(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


lines = [
    "// Generated from No-Intro SNES and Satellaview DATs by win32/generate_kaillera_game_names.py.",
    '#include "kaillera_game_names.h"',
    "#include <cstring>",
    "",
    "struct GameNameEntry {",
    "  unsigned char sha256[32];",
    "  const char *name;",
    "};",
    "",
    "static const GameNameEntry game_names[] = {",
]
for digest, name in sorted(entries.items()):
    digest_bytes = ", ".join(f"0x{byte:02x}" for byte in bytes.fromhex(digest))
    lines.append("  {{" + digest_bytes + "}, " + cpp_string(name) + "},")
lines += [
    "};",
    "",
    "const char *KailleraGameNameForSHA256(const unsigned char *sha256) {",
    "  size_t lo = 0;",
    "  size_t hi = sizeof(game_names) / sizeof(game_names[0]);",
    "  while (lo < hi) {",
    "    size_t mid = lo + (hi - lo) / 2;",
    "    int cmp = memcmp(sha256, game_names[mid].sha256, 32);",
    "    if (cmp == 0)",
    "      return game_names[mid].name;",
    "    if (cmp < 0)",
    "      hi = mid;",
    "    else",
    "      lo = mid + 1;",
    "  }",
    "  return nullptr;",
    "}",
]
lines += [
    "",
    "// A few No-Intro entries have no SHA-256. Use size and CRC only for those.",
    "const char *KailleraGameNameForCRC(unsigned int size, unsigned int crc) {",
]
for (size, crc), name in sorted(fallback.items()):
    lines.append(f"  if (size == {size} && crc == 0x{crc:08x}u) return {cpp_string(name)};")
lines += ["  return nullptr;", "}"]
generated = "\n".join(lines) + "\n"
if args.check:
    if not OUTPUT.exists() or OUTPUT.read_text(encoding="utf-8") != generated:
        raise SystemExit(f"{OUTPUT} is out of date")
else:
    OUTPUT.write_text(generated, encoding="utf-8")
print(f"{OUTPUT} contains {len(entries)} SHA-256 and {len(fallback)} size/CRC entries")
