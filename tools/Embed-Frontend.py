"""Pack the shared frontend into the build output for the ESP32."""

import gzip
from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
output = Path(env.subst("$BUILD_DIR")) / "frontend"
output.mkdir(parents=True, exist_ok=True)

assets = {
    "index.html": "text/html; charset=utf-8",
    "styles.css": "text/css; charset=utf-8",
    "app.js": "text/javascript; charset=utf-8",
    "api.js": "text/javascript; charset=utf-8",
    "presentation.js": "text/javascript; charset=utf-8",
    "management.js": "text/javascript; charset=utf-8",
    "history.js": "text/javascript; charset=utf-8",
    "plant.svg": "image/svg+xml",
    "provision.html": "text/html; charset=utf-8",
    "provision.js": "text/javascript; charset=utf-8",
}

lines = [
    "#pragma once",
    "#include <cstddef>",
    "namespace planthub::platform::embedded {",
    "struct Asset { const char* path; const char* mime; const unsigned char* data; std::size_t size; };",
]
entries = []
for index, (name, mime) in enumerate(assets.items()):
    compressed = gzip.compress((project / "frontend" / name).read_bytes(), mtime=0)
    identifier = f"asset{index}"
    lines.append(f"inline constexpr unsigned char {identifier}[] = {{")
    for start in range(0, len(compressed), 20):
        lines.append("    " + ",".join(str(byte) for byte in compressed[start:start + 20]) + ",")
    lines.append("};")
    entries.append(f'    {{"/{name}", "{mime}", {identifier}, sizeof({identifier})}},')
lines += ["inline constexpr Asset assets[] = {", *entries, "};", "}", ""]

header = output / "FrontendAssets.generated.h"
contents = "\n".join(lines).encode("ascii")
if not header.exists() or header.read_bytes() != contents:
    header.write_bytes(contents)
env.Append(CPPPATH=[str(output)])
