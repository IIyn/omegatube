#!/usr/bin/env python3
"""Serves plugins being made to a dev build of OmegaTube, listed as official plugins (one-click install, no address
to type). The zips and the index are made again at each request of the index, so a change shows up as an update
the next time Settings › Interface opens.

  tools/plugin-index/serve_dev.py ../catppuccin-latte-omegatube-plugin ../glorious-omegatube-plugin --host 192.168.1.17

then build the app with the printed OMEGA_DEV_PLUGINS (TV emulator: --host 10.0.2.2) and install it. A plugin
folder holds plugin.json and the files it points to; tools/, README, LICENSE and the like are left out of the zip.
"""
import argparse
import hashlib
import http.server
import io
import json
import os
import socketserver
import sys
import zipfile

SKIP_DIRS = {".git", ".github", "tools", "__pycache__", "node_modules"}
KEEP_EXT = {".json", ".png", ".jpg", ".jpeg", ".webp", ".js"}   # what the app would unpack anyway (but .txt / .md)


def pack(folder):
    """The plugin as a zip in memory, the same bytes for the same files (fixed dates, sorted names)."""
    files = []
    for root, dirs, names in os.walk(folder):
        dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS and not d.startswith("."))
        for name in names:
            if os.path.splitext(name)[1].lower() in KEEP_EXT and not name.startswith("."):
                files.append(os.path.relpath(os.path.join(root, name), folder).replace(os.sep, "/"))
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel in sorted(files):
            info = zipfile.ZipInfo(rel, date_time=(2020, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            with open(os.path.join(folder, rel), "rb") as f:
                zf.writestr(info, f.read())
    return out.getvalue()


def localized(strings, text):
    if isinstance(text, str) and text.startswith("@"):
        return ((strings or {}).get("en") or {}).get(text[1:], text[1:])
    return text if isinstance(text, str) else ""


def build(folders, base_url):
    """{zip name: bytes}, index dict."""
    zips, plugins = {}, []
    for folder in folders:
        try:
            with open(os.path.join(folder, "plugin.json"), encoding="utf-8") as f:
                manifest = json.load(f)
            strings = None
            if os.path.isfile(os.path.join(folder, "strings.json")):
                with open(os.path.join(folder, "strings.json"), encoding="utf-8") as f:
                    strings = json.load(f)
        except (OSError, ValueError) as e:
            print("skipped %s: %s" % (folder, e), file=sys.stderr)
            continue
        plugin_id = manifest.get("id", "")
        data = pack(folder)
        zips[plugin_id + ".zip"] = data
        plugins.append({
            "id": plugin_id,
            "name": localized(strings, manifest.get("name")) + " (dev)",
            "author": localized(strings, manifest.get("author")),
            "description": localized(strings, manifest.get("description")),
            "version": manifest.get("version", ""),
            "sdk": manifest.get("sdk", ""),
            "url": base_url + plugin_id + ".zip",
            "sha256": hashlib.sha256(data).hexdigest(),
        })
    return zips, {"format": 1, "plugins": plugins}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folders", nargs="+", help="plugin folders (each with a plugin.json)")
    parser.add_argument("--host", required=True,
                        help="this computer's address as the TV sees it (local network IP; 10.0.2.2 from the emulator)")
    parser.add_argument("--port", type=int, default=8767)
    args = parser.parse_args()
    folders = [os.path.abspath(f) for f in args.folders]
    base_url = "http://%s:%d/" % (args.host, args.port)
    state = {"zips": {}}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/index.json":
                state["zips"], index = build(folders, base_url)
                body = json.dumps(index, ensure_ascii=False, indent=2).encode("utf-8")
                kind = "application/json"
            elif self.path.lstrip("/") in state["zips"]:
                body = state["zips"][self.path.lstrip("/")]
                kind = "application/zip"
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    _, index = build(folders, base_url)
    for p in index["plugins"]:
        print("serving %s %s (sdk %s)" % (p["id"], p["version"], p["sdk"]))
    print("\nbuild the app with:\n  OMEGA_DEV_PLUGINS=%sindex.json scripts/build-app.sh\n" % base_url)
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("0.0.0.0", args.port), Handler) as server:
        server.serve_forever()


if __name__ == "__main__":
    main()
