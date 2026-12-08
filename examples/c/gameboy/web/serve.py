#!/usr/bin/env python3
"""Static server for the CFabric Game Boy browser demo.

    python3 examples/c/gameboy/web/serve.py [--port 8000] [--bind 127.0.0.1]

Serves the repository root so the page can fetch `build/gb_core.wasm` and the
vendored ROMs. On top of `http.server` it:

  * answers `GET /health` (and `/healthz`) with 200 and a small JSON body, so
    process supervisors / container probes do not log a 404 every few seconds;
  * serves `.wasm` as `application/wasm` (needed for streaming instantiation on
    Python builds whose `mimetypes` does not map it), plus `.gb`, `.js`, `.mjs`;
  * sends `Cache-Control: no-store`, so rebuilding the module is picked up on
    reload instead of a stale cached one;
  * suppresses the per-request log for health checks (and everything with
    --quiet), keeping the terminal readable.

It is a development server: single process, no TLS, directory listing on.
"""
import argparse
import http.server
import os
import socketserver
import sys


class Handler(http.server.SimpleHTTPRequestHandler):
    server_version = "cfabric-demo/1.0"
    extensions_map = dict(http.server.SimpleHTTPRequestHandler.extensions_map)
    extensions_map.update({
        ".wasm": "application/wasm",
        ".gb": "application/octet-stream",
        ".gbc": "application/octet-stream",
        ".js": "text/javascript",
        ".mjs": "text/javascript",
        ".json": "application/json",
    })

    quiet = False

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):                      # noqa: N802 (http.server API)
        path = self.path.split("?", 1)[0]
        if path in ("/health", "/healthz"):
            body = (b'{"status":"ok","service":"cfabric-gameboy-web"}\n')
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if path == "/favicon.ico":
            # No icon shipped; answer it so browsers stop logging a 404.
            self.send_response(204)
            self.end_headers()
            return
        super().do_GET()

    def log_request(self, code="-", size="-"):
        path = self.path.split("?", 1)[0]
        if self.quiet or path in ("/health", "/healthz"):
            return
        super().log_request(code, size)

    def log_message(self, fmt, *args):
        if self.quiet:
            return
        super().log_message(fmt, *args)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_server(bind="127.0.0.1", port=8000, root=".", quiet=False):
    """Create (but do not start) the demo server. Used by the tests too."""
    handler = type("BoundHandler", (Handler,), {"quiet": quiet})
    return Server((bind, port), lambda *a, **kw: handler(*a, directory=root, **kw))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=8000)
    ap.add_argument("--bind", default="127.0.0.1",
                    help="address to bind (use 0.0.0.0 for phone/LAN access)")
    ap.add_argument("--root", default=os.getcwd(),
                    help="directory to serve (default: current directory)")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args(argv)

    srv = make_server(args.bind, args.port, os.path.abspath(args.root), args.quiet)
    host = "localhost" if args.bind in ("127.0.0.1", "::1") else args.bind
    print(f"Serving http://{host}:{srv.server_address[1]}/examples/c/gameboy/web/ "
          f"(Ctrl-C to stop)")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
