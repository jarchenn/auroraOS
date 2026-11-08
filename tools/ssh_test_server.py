#!/usr/bin/env python3
"""1.5: a host-side SSH server for tools/network2_test.py (ssh-session).

Runs inside build/ssh-venv (paramiko, pinned in tools/ssh_test_requirements.txt).
Listens on 127.0.0.1 only (QEMU's user networking shows it to the guest as
10.0.2.2), accepts one user with a password and/or one public key, and
serves `exec` requests:

  aurora-sha256        reads the channel's input to EOF, answers its SHA-256
  anything else        runs on this machine through the system shell
                       (cmd.exe on Windows) and returns its output and status

Prints one JSON line per event on stdout ({"event": "listening", "port": N},
"auth", "exec", "kex"), which the test reads.

  ssh_test_server.py --user U --password P [--pubkey FILE] [--hostkey FILE]
"""
import argparse
import base64
import hashlib
import os
import json
import socket
import subprocess
import sys
import threading

import paramiko
from paramiko.kex_curve25519 import KexCurve25519

# Dropbear's client sends its first key-exchange packet early, guessing
# the first algorithms of its lists (curve25519-sha256, ssh-ed25519; RFC
# 4253 7.1 "first_kex_packet_follows"). paramiko 3.5.1 does not discard a
# packet of a wrong guess, and it knows curve25519-sha256 only by its older
# name curve25519-sha256@libssh.org, so every guess would be "wrong" and
# the exchange hashes differ ("Bad hostkey signature" in dbclient). The
# test server therefore also offers the RFC 8731 name (the same algorithm)
# first and uses an Ed25519 host key, so Dropbear's guess is right.
paramiko.Transport._kex_info["curve25519-sha256"] = KexCurve25519
paramiko.Transport._preferred_kex = ("curve25519-sha256",) + tuple(
    k for k in paramiko.Transport._preferred_kex if k != "curve25519-sha256")


def emit(**kv):
    sys.stdout.write(json.dumps(kv) + "\n")
    sys.stdout.flush()


def load_pubkey(path):
    """The authorized key, read at each attempt (the test writes it once
    the guest has generated it)."""
    try:
        kind, b64 = open(path).read().split()[:2]
    except (OSError, ValueError, TypeError):
        return None
    return paramiko.PKey.from_type_string(kind, base64.b64decode(b64))


class Server(paramiko.ServerInterface):
    def __init__(self, user, password, pubkey_path):
        self.user, self.password = user, password
        self.pubkey = load_pubkey(pubkey_path) if pubkey_path else None
        self.exec_event = threading.Event()
        self.command = None

    def get_allowed_auths(self, username):
        return "publickey,password"

    def check_auth_password(self, username, password):
        ok = username == self.user and password == self.password
        emit(event="auth", method="password", user=username, ok=ok)
        return paramiko.AUTH_SUCCESSFUL if ok else paramiko.AUTH_FAILED

    def check_auth_publickey(self, username, key):
        ok = bool(self.pubkey) and username == self.user and key.get_base64() == self.pubkey.get_base64()
        emit(event="auth", method="publickey", user=username, key=key.get_name(), ok=ok)
        return paramiko.AUTH_SUCCESSFUL if ok else paramiko.AUTH_FAILED

    def check_channel_request(self, kind, chanid):
        return paramiko.OPEN_SUCCEEDED if kind == "session" else paramiko.OPEN_FAILED_ADMINISTRATIVELY_PROHIBITED

    def check_channel_pty_request(self, *a):
        return True

    def check_channel_env_request(self, *a):
        return True

    def check_channel_exec_request(self, channel, command):
        self.command = command.decode(errors="replace")
        self.exec_event.set()
        return True


def serve_exec(chan, command):
    emit(event="exec", command=command)
    if command == "aurora-sha256":
        h, n = hashlib.sha256(), 0
        while True:
            d = chan.recv(65536)
            if not d:
                break
            h.update(d)
            n += len(d)
        chan.sendall(f"{h.hexdigest()} {n}\n".encode())
        chan.send_exit_status(0)
        return
    r = subprocess.run(command, shell=True, capture_output=True, timeout=60)
    chan.sendall(r.stdout)
    if r.stderr:
        chan.sendall_stderr(r.stderr)
    chan.send_exit_status(r.returncode)


def handle(conn, args, hostkey, pubkey):
    t = paramiko.Transport(conn)
    t.add_server_key(hostkey)
    srv = Server(args.user, args.password, pubkey)
    try:
        t.start_server(server=srv)
        chan = t.accept(60)
        if chan is None:
            emit(event="error", what="no channel")
            return
        if not srv.exec_event.wait(30):
            emit(event="error", what="no exec request")
            return
        emit(event="kex", kex=t.kex_engine.__class__.__name__ if getattr(t, "kex_engine", None) else "",
             cipher=t.remote_cipher, mac=t.remote_mac, client=t.remote_version, hostkey=hostkey.get_name())
        serve_exec(chan, srv.command)
        chan.shutdown_write()
        chan.close()
    except Exception as e:  # report and keep serving
        emit(event="error", what=f"{type(e).__name__}: {e}")
    finally:
        t.close()


def main():
    if os.environ.get("SSH_TEST_LOG"):
        paramiko.util.log_to_file(os.environ["SSH_TEST_LOG"], level="DEBUG")
    ap = argparse.ArgumentParser()
    ap.add_argument("--user", required=True)
    ap.add_argument("--password", required=True)
    ap.add_argument("--pubkey")
    ap.add_argument("--hostkey")
    ap.add_argument("--hostkey-type", default="ed25519", choices=["rsa", "ecdsa", "ed25519"])
    a = ap.parse_args()
    if a.hostkey:
        hostkey = paramiko.Ed25519Key(filename=a.hostkey) if a.hostkey_type == "ed25519" else \
            paramiko.RSAKey(filename=a.hostkey)
    else:
        if a.hostkey_type == "ed25519":
            import io
            from cryptography.hazmat.primitives import serialization
            from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
            pem = Ed25519PrivateKey.generate().private_bytes(serialization.Encoding.PEM,
                                                             serialization.PrivateFormat.OpenSSH,
                                                             serialization.NoEncryption())
            hostkey = paramiko.Ed25519Key(file_obj=io.StringIO(pem.decode()))
        elif a.hostkey_type == "rsa":
            hostkey = paramiko.RSAKey.generate(2048)
        else:
            hostkey = paramiko.ECDSAKey.generate()
    pubkey = a.pubkey
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    s.listen(4)
    emit(event="listening", port=s.getsockname()[1], hostkey_fp=hostkey.fingerprint)
    while True:
        conn, _ = s.accept()
        threading.Thread(target=handle, args=(conn, a, hostkey, pubkey), daemon=True).start()


if __name__ == "__main__":
    main()
