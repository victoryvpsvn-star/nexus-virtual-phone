#!/usr/bin/env python3
"""Mock qemu-system-x86_64 for integration testing Nexus.
Speaks the minimal QMP protocol Nexus uses."""
import sys, os, socket, time, json, threading

args = sys.argv[1:]
qmp_port = None
pidfile = None
for i, a in enumerate(args):
    if a == "-qmp" and i + 1 < len(args):
        spec = args[i + 1]
        qmp_port = int(spec.split(":")[2].split(",")[0])
    if a == "-pidfile" and i + 1 < len(args):
        pidfile = args[i + 1]

if pidfile:
    with open(pidfile, "w") as f:
        f.write(str(os.getpid()))

if qmp_port is None:
    time.sleep(3600)  # plain sleep if no qmp

srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", qmp_port))
srv.listen(2)

shutdown = threading.Event()

def handle(conn):
    greeting = ('{"QMP":{"version":{"qemu":{"micro":7,"minor":2,"major":8},'
                '"package":""},"capabilities":[]}}\n').encode()
    conn.sendall(greeting)
    buf = b""
    powerdown_seen = False
    while True:
        try:
            data = conn.recv(4096)
        except OSError:
            break
        if not data:
            break
        buf += data
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            try:
                msg = json.loads(line)
            except Exception:
                continue
            cmd = msg.get("execute", "")
            rid = msg.get("id", "")
            if cmd == "qmp_capabilities":
                resp = {"return": {}}
            elif cmd == "query-status":
                resp = {"return": {"status": "running", "running": True}}
            elif cmd == "system_powerdown":
                resp = {"return": {}}
                powerdown_seen = True
            elif cmd == "screendump":
                fn = msg.get("arguments", {}).get("filename", "/tmp/shot.png")
                try:
                    with open(fn, "wb") as f:
                        f.write(b"\x89PNG\r\n\x1a\nMOCK")
                except OSError:
                    pass
                resp = {"return": {}}
            else:
                resp = {"return": {}}
            if rid:
                resp["id"] = rid
            conn.sendall((json.dumps(resp) + "\n").encode())
            if powerdown_seen:
                time.sleep(0.3)
                shutdown.set()
                return

while not shutdown.is_set():
    srv.settimeout(1.0)
    try:
        conn, _ = srv.accept()
    except socket.timeout:
        continue
    t = threading.Thread(target=handle, args=(conn,), daemon=True)
    t.start()
time.sleep(0.2)
sys.exit(0)
