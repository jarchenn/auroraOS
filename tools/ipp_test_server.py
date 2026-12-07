#!/usr/bin/env python3
"""2.4: a host-side IPP test printer for tools/desktop24_test.py (print-ipp).

HTTP/1.1 POST with Content-Type application/ipp (RFC 8010): the request
is parsed independently of Aurora's encoder (version, operation, request
id, attribute groups with every value), Print-Job is accepted and its
document bytes are kept exactly as they arrived; other operations get
server-error-operation-not-supported. Listens on 127.0.0.1 only."""
import http.server
import struct
import threading


def parse_ipp(data: bytes):
    """(version, operation, request_id, {group: [(tag, name, value bytes)]}, document)."""
    if len(data) < 9:
        raise ValueError("short IPP message")
    ver, op, rid = struct.unpack_from(">HHI", data, 0)
    i, groups, cur, name = 8, {}, None, None
    while True:
        if i >= len(data):
            raise ValueError("no end-of-attributes tag")
        tag = data[i]
        i += 1
        if tag == 0x03:
            break
        if tag < 0x10:
            cur = tag
            groups.setdefault(cur, [])
            continue
        if cur is None:
            raise ValueError("attribute before a group tag")
        nl = struct.unpack_from(">H", data, i)[0]
        i += 2
        if nl:
            name = data[i:i + nl].decode()
        i += nl
        vl = struct.unpack_from(">H", data, i)[0]
        i += 2
        if i + vl > len(data):
            raise ValueError("value past the end")
        groups[cur].append((tag, name, data[i:i + vl]))
        i += vl
    return ver, op, rid, groups, data[i:]


def attr(tag, name, value: bytes):
    return struct.pack(">BH", tag, len(name)) + name.encode() + struct.pack(">H", len(value)) + value


class Printer:
    def __init__(self):
        self.jobs = []      # dicts: attributes, document bytes, path
        self.errors = []
        printer = self

        class H(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_POST(self):
                n = int(self.headers.get("Content-Length", "0"))
                body = b""
                while len(body) < n:
                    chunk = self.rfile.read(n - len(body))
                    if not chunk:
                        break
                    body += chunk
                status, rid, job_id = 0x0000, 0, 0
                try:
                    if self.headers.get("Content-Type") != "application/ipp":
                        raise ValueError(f"Content-Type {self.headers.get('Content-Type')}")
                    ver, op, rid, groups, doc = parse_ipp(body)
                    ops = {name: val for tag, name, val in groups.get(0x01, [])}
                    names = [name for tag, name, val in groups.get(0x01, [])]
                    if names[:2] != ["attributes-charset", "attributes-natural-language"]:
                        raise ValueError(f"operation attributes start with {names[:2]}")
                    if op != 0x0002:
                        status = 0x0501  # server-error-operation-not-supported
                    else:
                        job_id = len(printer.jobs) + 1
                        printer.jobs.append({"version": ver, "request_id": rid, "path": self.path,
                                             "attrs": {k: v.decode(errors="replace") for k, v in ops.items()},
                                             "document": doc, "job_id": job_id})
                except (ValueError, struct.error, IndexError) as e:
                    printer.errors.append(str(e))
                    status = 0x0400  # client-error-bad-request
                out = struct.pack(">HHI", 0x0101, status, rid) + b"\x01"
                out += attr(0x47, "attributes-charset", b"utf-8") + attr(0x48, "attributes-natural-language", b"en")
                if job_id:
                    out += b"\x02" + attr(0x21, "job-id", struct.pack(">i", job_id))
                    out += attr(0x23, "job-state", struct.pack(">i", 9))  # completed
                out += b"\x03"
                self.send_response(200)
                self.send_header("Content-Type", "application/ipp")
                self.send_header("Content-Length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def stop(self):
        self.httpd.shutdown()
        self.httpd.server_close()
