#!/usr/bin/env python3
"""Serves this folder on localhost:8000 (or the port given) and says back what a multipart POST to /upload had: for upload.html."""
import hashlib
import os
import sys
from email.parser import BytesParser
from email.policy import default
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer


class Handler(SimpleHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        message = BytesParser(policy=default).parsebytes(b"Content-Type: " + self.headers["Content-Type"].encode() + b"\r\n\r\n" + body)
        said = []
        for part in message.iter_parts():
            data = part.get_payload(decode=True) or b""
            name = part.get_param("name", header="content-disposition")
            said.append(f"{name}: {part.get_filename()} {len(data)} bytes sha {hashlib.sha256(data).hexdigest()[:12]}" if part.get_filename() is not None else f"{name}: {data.decode()}")
        answer = "; ".join(said).encode()
        print("UPLOAD", answer.decode(), flush=True)
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(answer)))
        self.end_headers()
        self.wfile.write(answer)


os.chdir(os.path.dirname(os.path.abspath(__file__)))
ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1]) if len(sys.argv) > 1 else 8000), Handler).serve_forever()
