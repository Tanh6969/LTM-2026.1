#!/usr/bin/env python3
"""Kiểm thử bin/mail_server với SMTP server giả (tools/smtp_debug.py). Chạy: make test-mail

Test đóng vai Go: gửi khung MAIL_SEND, kiểm tra mã trả lời và thư mà SMTP server nhận được.
"""
import base64
import os
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from smtp_debug import DebugSMTP  # noqa: E402

BIN = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, "bin", "mail_server")
MSG = b"Subject: thu\r\n\r\ndong 1\r\n.\r\n..hai cham\r\nkhong co CR\ncuoi"
WANT = b"From: QAirline <shop@example.com>\r\nSubject: thu\r\n\r\ndong 1\r\n.\r\n..hai cham\r\nkhong co CR\r\ncuoi\r\n"
tmp = tempfile.TemporaryDirectory()


def make_cert(name):
    cert, key = (os.path.join(tmp.name, f"{name}.{e}") for e in ("crt", "key"))
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", f"/CN={name}",
                    "-addext", f"subjectAltName=DNS:{name}", "-keyout", key, "-out", cert], check=True, capture_output=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    return cert, ctx


def free_port():
    with socket.create_server(("127.0.0.1", 0)) as s:
        return s.getsockname()[1]


class Mailer:
    """Chạy một mail_server với cấu hình riêng."""

    def __init__(self, smtp_port, **env):
        self.port = free_port()
        base = {k: v for k, v in os.environ.items() if not k.startswith("SMTP_")}
        base |= {"SMTP_HOST": "localhost", "SMTP_PORT": str(smtp_port), "SMTP_FROM": "shop@example.com", "LOG_FILE": "-"} | env
        self.p = subprocess.Popen([BIN, str(self.port), "/khong/co"], env=base, cwd=tmp.name,
                                  stderr=subprocess.PIPE, text=True)
        end = time.time() + 10
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", self.port), 40)
                return
            except OSError:
                assert self.p.poll() is None and time.time() < end, self.p.stderr.read()
                time.sleep(0.02)

    def send(self, to=b"khach@example.com", msg=MSG, typ=0x0901):
        body = to + b"\n" + msg
        self.s.sendall(struct.pack(">HBBHHIQI", 0x4C54, 1, 1, typ, 0, 0, 77, len(body)) + body)
        f = self.s.makefile("rb")
        _, _, kind, rtyp, status, _, rid, length = struct.unpack(">HBBHHIQI", f.read(24))
        assert (kind, rtyp, rid) == (2, typ, 77)
        return status, f.read(length).decode()

    def stop(self):
        self.s.close()
        self.p.terminate()
        return self.p.communicate(timeout=10)[1]


count = 0


def check(name, cond, detail=""):
    global count
    count += 1
    print("OK  " if cond else "FAIL", name, "" if cond else detail)
    if not cond:
        sys.exit(1)


def run(name, want, text, server, to=b"khach@example.com", **env):
    m = Mailer(server.start().port, **env)
    status, err = m.send(to)
    log = m.stop()
    check(name, status == want and text in err, (status, err, log, server.commands))
    check(f"  {name}: log khong lo mat khau", "bimat" not in log and "YmltYXQ" not in log, log)
    return server


cert, good = make_cert("localhost")
_, wrong = make_cert("khac.example")
PLAIN = {"SMTP_TLS": "none"}
AUTH = {"SMTP_USER": "shop@example.com", "SMTP_PASS": "bimat"}
TLS = AUTH | {"SMTP_TLS": "starttls", "SMTP_CA_FILE": cert}

s = run("khong TLS, noi dung nguyen ven", 0, "", DebugSMTP(), **PLAIN)
check("  dot stuffing va CRLF", s.mails == [("RCPT TO:<khach@example.com>", WANT)], s.mails)
s = run("STARTTLS + AUTH", 0, "", DebugSMTP(tls=good), **TLS)
token = base64.b64encode(b"\0shop@example.com\0bimat").decode()
check("  AUTH chi sau STARTTLS", s.commands.index("STARTTLS") < s.commands.index("AUTH PLAIN " + token) and s.mails[0][1] == WANT)
run("TLS ngay tu dau (ssl)", 0, "", DebugSMTP(tls=good, implicit=True), **TLS | {"SMTP_TLS": "ssl"})

s = run("server khong co STARTTLS", 503, "STARTTLS", DebugSMTP(), **TLS)
check("  khong gui AUTH khi chua ma hoa", not any(c.startswith("AUTH") for c in s.commands), s.commands)
s = run("chung chi khong tin cay", 503, "chung chi", DebugSMTP(tls=good), **TLS | {"SMTP_CA_FILE": ""})
check("  khong gui AUTH cho server gia", not any(c.startswith("AUTH") for c in s.commands), s.commands)
run("chung chi sai ten mien", 503, "chung chi", DebugSMTP(tls=wrong), **TLS | {"SMTP_CA_FILE": os.path.join(tmp.name, "khac.example.crt")})

run("sai mat khau thi cho thu lai", 503, "SMTP_PASS", DebugSMTP(tls=good, replies={"AUTH": "535 bad"}), **TLS)
run("nguoi nhan khong ton tai", 400, "550", DebugSMTP(replies={"RCPT": "550 no such user"}), **PLAIN)
run("server ban (4xx)", 503, "451", DebugSMTP(replies={"RCPT": "451 try later"}), **PLAIN)
run("thu bi tu choi sau DATA", 400, "554", DebugSMTP(replies={"END": "554 spam"}), **PLAIN)
run("loi o QUIT khong lam gui lai", 0, "", DebugSMTP(replies={"QUIT": "500 hu"}), **PLAIN)
s = run("chan chen lenh SMTP vao dia chi", 400, "khong hop le", DebugSMTP(), to=b"a@b.com>\r\nRCPT TO:<x@y.com", **PLAIN)
check("  khong mo ket noi SMTP", not s.commands, s.commands)
m = Mailer(free_port(), **PLAIN)
check("SMTP server khong chay", m.send()[0] == 503)
check("sai loai thong diep, ket noi van dung duoc", m.send(typ=0x0102)[0] == 400 and m.send()[0] == 503)
m.stop()

r = subprocess.run([BIN, str(free_port()), "/khong/co"], env=os.environ | AUTH | PLAIN | {"SMTP_HOST": "localhost"},
                   capture_output=True, text=True, timeout=10)
check("tu choi gui mat khau khong ma hoa", r.returncode == 1 and "khong ma hoa" in r.stderr, r)

big = b"Subject: to\r\n\r\n" + b"x" * 70 + b"\r\n"
big += (b"y" * 76 + b"\r\n") * 12000
s = DebugSMTP(tls=good).start()
m = Mailer(s.port, **TLS)
check("thu gan 1 MiB qua TLS", m.send(msg=big)[0] == 0 and s.mails[0][1].endswith(big))
m.stop()
print(f"{count} kiem tra deu dat")
