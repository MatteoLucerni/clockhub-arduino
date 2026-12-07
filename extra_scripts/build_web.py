import gzip
import hashlib
import os

Import("env")

ASSETS = [
    ("APP_CSS", "app.css"),
    ("APP_JS", "app.js"),
]


def to_c_array(name, data):
    lines = []
    for i in range(0, len(data), 20):
        lines.append("  " + ", ".join("0x%02x" % b for b in data[i:i + 20]) + ",")
    return (
        "static const uint8_t " + name + "_GZ[] = {\n"
        + "\n".join(lines)
        + "\n};\nstatic const size_t " + name + "_GZ_LEN = sizeof(" + name + "_GZ);\n"
    )


def generate_web_assets(env_obj):
    project_dir = env_obj.subst("$PROJECT_DIR")
    web_dir = os.path.join(project_dir, "web")
    out_path = os.path.join(project_dir, "src", "web_assets.h")

    digest = hashlib.sha1()
    blocks = []
    for name, filename in ASSETS:
        with open(os.path.join(web_dir, filename), "rb") as f:
            raw = f.read()
        packed = gzip.compress(raw, compresslevel=9, mtime=0)
        digest.update(packed)
        blocks.append(to_c_array(name, packed))
        print("[build_web.py] %s: %d bytes -> %d bytes gzipped" % (filename, len(raw), len(packed)))

    content = (
        "#pragma once\n\n#include <stdint.h>\n#include <stddef.h>\n\n"
        + "#define WEB_ASSETS_VERSION \"" + digest.hexdigest()[:10] + "\"\n\n"
        + "\n".join(blocks)
    )

    if os.path.isfile(out_path):
        with open(out_path, "r") as f:
            if f.read() == content:
                return
    with open(out_path, "w", newline="\n") as f:
        f.write(content)


generate_web_assets(env)
