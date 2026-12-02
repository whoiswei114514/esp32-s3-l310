"""Pack the pinned Gutenprint XML profiles into the production application."""
import hashlib
import json
import zlib
from pathlib import Path

Import("env")  # noqa: F821

root = Path(env.subst("$PROJECT_DIR"))
generated = Path(env.subst("$BUILD_DIR")) / "generated"
generated.mkdir(parents=True, exist_ok=True)
manifest = json.loads((root / "test_assets" / "profiles.json").read_text(encoding="utf-8-sig"))
lines = ['#include "gp_profiles.h"', "namespace app { namespace gp_profiles {"]
entries = []
for index, profile in enumerate(manifest["profiles"]):
    relative = Path(profile["path"])
    if relative.is_absolute() or ".." in relative.parts or relative.suffix != ".xml":
        raise ValueError("Invalid Gutenprint profile path")
    source = root / "test_assets" / "gp" / relative
    raw = source.read_bytes()
    if len(raw) != profile["bytes"] or hashlib.sha256(raw).hexdigest() != profile["sha256"]:
        raise ValueError(f"Pinned Gutenprint profile changed: {relative}")
    packed = zlib.compress(raw, 9)
    lines.append(f"static const uint8_t profile_{index}[] = {{")
    for start in range(0, len(packed), 24):
        lines.append(",".join(f"0x{byte:02x}" for byte in packed[start:start + 24]) + ",")
    lines.append("};")
    entries.append(
        '{"%s",profile_%d,%d,%d,0x%08x,"%s"}'
        % ("/gp/" + relative.as_posix(), index, len(packed), len(raw), zlib.crc32(raw), profile["sha256"])
    )
lines += ["const Asset assets[] = {", ",\n".join(entries), "};",
          "const size_t assetCount = sizeof(assets) / sizeof(assets[0]);", "} }", ""]
output = generated / "gp_assets.cpp"
content = "\n".join(lines)
if not output.exists() or output.read_text(encoding="ascii") != content:
    output.write_text(content, encoding="ascii")
env.Append(CPPPATH=[str(root / "include")])
env.BuildSources(str(generated / "objects"), str(generated), src_filter="+<gp_assets.cpp>")
