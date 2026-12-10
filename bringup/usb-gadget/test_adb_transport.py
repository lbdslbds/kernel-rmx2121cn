#!/usr/bin/env python3
"""Exercise RSA rejection, fresh challenges and the installed adb CLI in CI."""
import os
from pathlib import Path
import socket
import struct
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import threading


def packet(sock, cmd, a, b, payload):
    word = int.from_bytes(cmd, "little")
    sock.sendall(struct.pack("<6I", word, a, b, len(payload), sum(payload), ~word & 0xffffffff) + payload)


def challenge(sock):
    h = sock.recv(24, socket.MSG_WAITALL)
    cmd, a, b, size, _, _ = struct.unpack("<4s5I", h)
    assert (cmd, a, b, size) == (b"AUTH", 1, 0, 20)
    return sock.recv(20, socket.MSG_WAITALL)


def launch(fd, key):
    return sp.Popen([binary, str(fd), str(key)], pass_fds=(fd,))


def reject(key):
    left, right = socket.socketpair()
    child = launch(right.fileno(), key)
    right.close()
    with left:
        left.settimeout(5)
        packet(left, b"CNXN", 0x01000001, 4096, b"host::\0")
        first = challenge(left)
        packet(left, b"AUTH", 2, 0, bytes(256))
        assert challenge(left) != first
        packet(left, b"AUTH", 3, 0, b"untrusted\0")
        assert left.recv(1) == b""
    assert child.wait(timeout=5) == 4
    left, right = socket.socketpair()
    child = launch(right.fileno(), key)
    right.close()
    with left:
        left.settimeout(5)
        packet(left, b"OPEN", 1, 0, b"shell:id\0")
        assert left.recv(1) == b""
    assert child.wait(timeout=5) == 4


def main():
    global binary
    binary = str(Path(sys.argv[1]).resolve())
    with TemporaryDirectory() as tmp, socket.socket() as server:
        home = Path(tmp)
        keys = home / ".android"
        keys.mkdir(mode=0o700)
        env = dict(os.environ, HOME=tmp, ANDROID_USER_HOME=str(keys))
        key = keys / "adbkey"
        pub = home / "host.pem"
        def adb(*args):
            return sp.check_output(["adb", "-P", "5049", *args], env=env, timeout=15)
        adb("keygen", str(key))
        sp.run(["openssl", "pkey", "-in", key, "-pubout", "-out", pub], check=True)
        reject(pub)
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        target = "127.0.0.1:" + str(server.getsockname()[1])
        def worker():
            conn, _ = server.accept()
            with conn:
                process = launch(conn.fileno(), pub)
            process.wait(timeout=60)
        threading.Thread(target=worker, daemon=True).start()
        try:
            adb("start-server")
            adb("connect", target)
            adb("-s", target, "wait-for-device")
            assert adb("-s", target, "shell", "uname -m").strip() == b"aarch64"
            data = adb("-s", target, "shell", "head -c 8192 /dev/zero")
            assert data == bytes(8192)
            assert adb("-s", target, "shell", "echo approved").strip() == b"approved"
            print("Passed rejection, fresh challenge, authenticated shell and binary output")
        finally:
            adb("kill-server")


if __name__ == "__main__":
    main()
