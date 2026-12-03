"""Regenerate the Kaillera name table from data/cheats.bml."""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "data" / "cheats.bml"
OUTPUT = ROOT / "win32" / "kaillera_game_names.cpp"

entries = re.findall(
    r"^cartridge sha256:([0-9a-f]{64})\s*\n  name:([^\r\n]+)",
    SOURCE.read_text(encoding="utf-8"),
    re.MULTILINE,
)
if not entries or len({digest for digest, _ in entries}) != len(entries):
    raise ValueError("Missing or duplicate SHA-256 cartridge entries in cheats.bml")


def cpp_string(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


lines = [
    "// Generated from data/cheats.bml by win32/generate_kaillera_game_names.py.",
    "// Only cartridge names and SHA-256 checksums are embedded in the executable.",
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
for digest, name in sorted(entries):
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
OUTPUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
print(f"Wrote {len(entries)} game names to {OUTPUT}")
