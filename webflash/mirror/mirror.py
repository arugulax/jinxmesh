#!/usr/bin/env python3
"""
A local mirror of the JinxMesh web flasher, on its development branch.

Serves the site's working tree (the gh-pages-dev checkout) as it is, with three changes:
  - flash/flasher.json gains the development builds as a firmware line of their own (first, chosen by default)
    and a "relay";
  - /firmware-dev/ holds those builds (latest.json, builds.json, the images), from the folder given;
  - /relay?url=... passes downloads through from the sources a page may not read itself (GitHub's release
    downloads send no CORS header). Only Contournado's releases are passed; nothing is kept here.

    mirror.py --site ~/github_forks/jinxmesh-site --firmware ~/github_forks/webflash/mirror/firmware-dev --port 8379
"""
import argparse
import json
from pathlib import Path

import aiohttp
from aiohttp import web

RELAYED = ("https://github.com/Contournado/contournado/releases/download/",)
AGENT = "JinxMesh-flasher-mirror/1 (+https://github.com/arugulax/jinxmesh)"


def make_app(site: Path, firmware: Path, title: str) -> web.Application:
    app = web.Application()

    async def flasher_json(_request):
        read = json.loads((site / "flash" / "flasher.json").read_text())
        dev = {
            "id": "dev",
            "title": title,
            "summary": "The development builds: Meshtastic, MeshCore, or Reticulum, chosen at every start. "
                       "Untested; for testing only.",
            "dir": "../firmware-dev/",
            "experimental": True,
            "tag": "dev",
        }
        read["lines"] = [dev] + [line for line in read.get("lines", []) if line.get("id") != "dev"]
        read["relay"] = "../relay?url="
        return web.json_response(read, headers={"Cache-Control": "no-cache"})

    async def relay(request):
        url = request.query.get("url", "")
        if not url.startswith(RELAYED) or ".." in url:
            raise web.HTTPForbidden(text="only Contournado's release downloads are passed through")
        timeout = aiohttp.ClientTimeout(total=None, sock_connect=20, sock_read=120)
        async with aiohttp.ClientSession(timeout=timeout, headers={"User-Agent": AGENT}) as session:
            async with session.get(url, allow_redirects=True) as upstream:
                if upstream.status != 200:
                    raise web.HTTPBadGateway(text=f"{url} answered {upstream.status}")
                response = web.StreamResponse(headers={
                    "Content-Type": upstream.headers.get("Content-Type", "application/octet-stream"),
                    "Cache-Control": "no-store",
                })
                if upstream.content_length is not None:
                    response.content_length = upstream.content_length
                await response.prepare(request)
                async for chunk in upstream.content.iter_chunked(1 << 16):
                    await response.write(chunk)
                await response.write_eof()
                return response

    async def firmware_file(request):
        name = request.match_info["name"]
        path = (firmware / name).resolve()
        if path.parent != firmware.resolve() or not path.is_file():
            raise web.HTTPNotFound()
        return web.FileResponse(path, headers={"Cache-Control": "no-cache"})

    async def site_file(request):
        rel = request.match_info.get("path", "")
        path = (site / rel).resolve()
        if site.resolve() not in path.parents and path != site.resolve():
            raise web.HTTPNotFound()
        if path.is_dir():
            if not rel.endswith("/") and rel:
                raise web.HTTPFound(request.path + "/")
            path = path / "index.html"
        if not path.is_file() or "/.git" in str(path):
            raise web.HTTPNotFound()
        return web.FileResponse(path, headers={"Cache-Control": "no-cache"})

    app.router.add_get("/flash/flasher.json", flasher_json)
    app.router.add_get("/relay", relay)
    app.router.add_get("/firmware-dev/{name}", firmware_file)
    app.router.add_get("/{path:.*}", site_file)
    return app


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--site", type=Path, required=True)
    p.add_argument("--firmware", type=Path, required=True)
    p.add_argument("--port", type=int, default=8379)
    p.add_argument("--title", default="JinxMesh Unified (development)")
    a = p.parse_args()
    web.run_app(make_app(a.site.expanduser(), a.firmware.expanduser(), a.title), host="127.0.0.1", port=a.port)


if __name__ == "__main__":
    main()
