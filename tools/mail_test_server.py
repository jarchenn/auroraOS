#!/usr/bin/env python3
"""2.4: a host-side IMAP and SMTP test server over TLS for the Mail app
(tools/desktop24_test.py). Never a real mail server: it listens on
127.0.0.1 only, the guest reaches it through slirp at 10.0.2.2.

IMAPS (TLS from the first byte): CAPABILITY, LOGIN, SELECT INBOX,
FETCH n:m (BODY.PEEK[HEADER.FIELDS (...)]) and FETCH n (BODY.PEEK[TEXT])
with literals, LOGOUT. SMTPS: EHLO, AUTH PLAIN, MAIL FROM, RCPT TO, DATA
(dot-unstuffed), QUIT. The certificate is for HOST, issued by the test CA
of tools/update_keys.py (the one test images trust under
/system/etc/update/ca.pem); a guest that does not trust it cannot log in.
Everything the client sent is logged for the test to check."""
import base64
import re
import socket
import ssl
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import update_keys  # noqa: E402

HOST = "mail.aurora.test"
USER, PASSWORD = "ada@aurora.test", "correct horse"


def make_cert(workdir: Path, openssl: str):
    workdir.mkdir(parents=True, exist_ok=True)
    (workdir / "ca.key").write_text(update_keys.ca_key_pem(), newline="\n")
    key, csr, crt, ext = (workdir / n for n in ("mail.key", "mail.csr", "mail.pem", "mail.ext"))
    ext.write_text(f"subjectAltName=DNS:{HOST}\nbasicConstraints=CA:FALSE\n")
    for args in (["req", "-newkey", "rsa:2048", "-nodes", "-keyout", str(key), "-out", str(csr), "-subj",
                  f"/CN={HOST}", "-sha256"],
                 # valid from yesterday: the guest's clock may be a little behind the host's
                 ["x509", "-req", "-in", str(csr), "-out", str(crt), "-sha256", "-extfile", str(ext),
                  "-not_before", time.strftime("%Y%m%d%H%M%SZ", time.gmtime(time.time() - 86400)),
                  "-not_after", time.strftime("%Y%m%d%H%M%SZ", time.gmtime(time.time() + 30 * 86400)),
                  "-CA", str(update_keys.TEST_CA_PEM), "-CAkey", str(workdir / "ca.key"), "-set_serial",
                  str(int(time.time()))]):
        r = subprocess.run([openssl] + args, capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"openssl {args[0]}: {r.stderr[-600:]}")
    chain = workdir / "mail-chain.pem"
    chain.write_bytes(crt.read_bytes() + update_keys.TEST_CA_PEM.read_bytes())
    return key, chain


class MailServer:
    def __init__(self, key, chain, inbox):
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(str(chain), str(key))
        self.inbox = list(inbox)       # raw RFC 5322 messages (bytes, CRLF)
        self.sent = []                 # (mail_from, rcpt, data bytes) received over SMTP
        self.log = []
        self.logins = []
        self.handshake_failures = 0
        self.socks = []
        self.imap_port = self._listen(self._imap)
        self.smtp_port = self._listen(self._smtp)

    def _listen(self, handler):
        s = socket.socket()
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(("127.0.0.1", 0))
        s.listen(8)
        self.socks.append(s)

        def loop():
            while True:
                try:
                    c, _ = s.accept()
                except OSError:
                    return
                threading.Thread(target=self._serve, args=(c, handler), daemon=True).start()
        threading.Thread(target=loop, daemon=True).start()
        return s.getsockname()[1]

    def _serve(self, c, handler):
        try:
            c.settimeout(60)
            t = self.ctx.wrap_socket(c, server_side=True)
        except (ssl.SSLError, OSError) as e:
            self.handshake_failures += 1
            self.log.append(f"handshake failed: {e}")
            c.close()
            return
        try:
            handler(t, t.makefile("rb"))
        except (OSError, ValueError) as e:
            self.log.append(f"connection error: {e}")
        finally:
            t.close()

    def stop(self):
        for s in self.socks:
            s.close()

    # ---- IMAP ----------------------------------------------------------------
    def _imap(self, t, f):
        t.sendall(b"* OK [CAPABILITY IMAP4rev1] Aurora test IMAP server ready\r\n")
        authed = False
        while True:
            line = f.readline()
            if not line:
                return
            line = line.decode(errors="replace").rstrip("\r\n")
            self.log.append("IMAP C: " + (line if "LOGIN" not in line.upper() else line.split()[0] + " LOGIN ..."))
            parts = line.split(" ", 2)
            tag, cmd = parts[0], (parts[1].upper() if len(parts) > 1 else "")
            arg = parts[2] if len(parts) > 2 else ""
            if cmd == "CAPABILITY":
                t.sendall(b"* CAPABILITY IMAP4rev1\r\n" + tag.encode() + b" OK done\r\n")
            elif cmd == "LOGIN":
                m = re.match(r'"((?:[^"\\]|\\.)*)" "((?:[^"\\]|\\.)*)"$', arg)
                user, pw = (re.sub(r"\\(.)", r"\1", m.group(i)) for i in (1, 2)) if m else ("", "")
                authed = (user, pw) == (USER, PASSWORD)
                self.logins.append((user, authed))
                t.sendall(tag.encode() + (b" OK logged in\r\n" if authed else b" NO wrong password\r\n"))
            elif not authed:
                t.sendall(tag.encode() + b" BAD log in first\r\n")
            elif cmd == "SELECT":
                t.sendall(f"* {len(self.inbox)} EXISTS\r\n* 0 RECENT\r\n{tag} OK [READ-WRITE] SELECT done\r\n".encode())
            elif cmd == "FETCH":
                m = re.match(r"(\d+)(?::(\d+))? \(BODY\.PEEK\[(HEADER\.FIELDS \(([A-Z ]+)\)|TEXT)\]\)$", arg)
                if not m:
                    t.sendall(tag.encode() + b" BAD unsupported FETCH\r\n")
                    continue
                a, b = int(m.group(1)), int(m.group(2) or m.group(1))
                for n in range(a, min(b, len(self.inbox)) + 1):
                    msg = self.inbox[n - 1]
                    head, _, body = msg.partition(b"\r\n\r\n")
                    if m.group(4):
                        want = m.group(4).split()
                        keep = [h for h in head.split(b"\r\n") if h.split(b":")[0].decode().upper() in want]
                        data = b"\r\n".join(keep) + b"\r\n\r\n"
                        item = f"BODY[HEADER.FIELDS ({m.group(4)})]"
                    else:
                        data, item = body, "BODY[TEXT]"
                    t.sendall(f"* {n} FETCH ({item} {{{len(data)}}}\r\n".encode() + data + b")\r\n")
                t.sendall(tag.encode() + b" OK FETCH done\r\n")
            elif cmd == "LOGOUT":
                t.sendall(b"* BYE\r\n" + tag.encode() + b" OK bye\r\n")
                return
            else:
                t.sendall(tag.encode() + b" BAD unknown command\r\n")

    # ---- SMTP ----------------------------------------------------------------
    def _smtp(self, t, f):
        t.sendall(b"220 mail.aurora.test ESMTP Aurora test server\r\n")
        authed, mail_from, rcpt = False, None, []
        while True:
            line = f.readline()
            if not line:
                return
            line = line.decode(errors="replace").rstrip("\r\n")
            self.log.append("SMTP C: " + (line if not line.upper().startswith("AUTH") else "AUTH PLAIN ..."))
            up = line.upper()
            if up.startswith("EHLO") or up.startswith("HELO"):
                t.sendall(b"250-mail.aurora.test\r\n250-AUTH PLAIN\r\n250 8BITMIME\r\n")
            elif up.startswith("AUTH PLAIN "):
                try:
                    _, user, pw = base64.b64decode(line[11:]).decode().split("\0")
                except ValueError:
                    user, pw = "", ""
                authed = (user, pw) == (USER, PASSWORD)
                self.logins.append((user, authed))
                t.sendall(b"235 ok\r\n" if authed else b"535 wrong password\r\n")
            elif not authed:
                t.sendall(b"530 log in first\r\n")
            elif up.startswith("MAIL FROM:"):
                mail_from = line[10:].strip()
                t.sendall(b"250 ok\r\n")
            elif up.startswith("RCPT TO:"):
                rcpt.append(line[8:].strip())
                t.sendall(b"250 ok\r\n")
            elif up == "DATA":
                t.sendall(b"354 go ahead\r\n")
                data = b""
                while True:
                    l = f.readline()
                    if not l or l == b".\r\n":
                        break
                    data += l[1:] if l.startswith(b"..") else l
                self.sent.append((mail_from, list(rcpt), data))
                t.sendall(b"250 queued\r\n")
                rcpt = []
            elif up == "QUIT":
                t.sendall(b"221 bye\r\n")
                return
            else:
                t.sendall(b"502 not implemented\r\n")


def sample_inbox():
    def msg(frm, subj, date, body):
        return (f"From: {frm}\r\nTo: <{USER}>\r\nSubject: {subj}\r\nDate: {date}\r\n"
                f"Content-Type: text/plain; charset=utf-8\r\n\r\n{body}").encode()
    return [
        msg("Grace <grace@aurora.test>", "Lunch on Friday", "Mon, 30 Nov 2026 09:15:00 +0000",
            "Hi Ada,\r\n\r\nshall we have lunch on Friday at noon?\r\n\r\nGrace\r\n"),
        msg("Build robot <ci@aurora.test>", "Nightly build passed", "Mon, 30 Nov 2026 06:00:00 +0000",
            "All 42 suites passed.\r\n.leading dot line\r\n"),
    ]
