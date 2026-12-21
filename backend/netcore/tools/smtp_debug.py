#!/usr/bin/env python3
"""SMTP server giả để thử gửi mail mà không cần Gmail: nhận thư rồi lưu thành file .eml.

Chạy:  python3 tools/smtp_debug.py [cổng=1025] [thư mục=mails]
mail.env tương ứng:
    SMTP_HOST=127.0.0.1
    SMTP_PORT=1025
    SMTP_TLS=none
    SMTP_FROM=demo@qairline.local
    (không có SMTP_USER)
Mở file .eml bằng Outlook/Thunderbird để xem thư và PDF đính kèm.

tests/test_mail_server.py dùng lại lớp này, thêm TLS và các kịch bản lỗi.
"""
import os
import socket
import ssl
import sys
import threading


class DebugSMTP:
    """replies: {lệnh: câu trả lời} để giả lập server từ chối, vd {"RCPT": "550 no such user"}."""

    def __init__(self, port=0, tls=None, implicit=False, replies=None, starttls=True, on_mail=None):
        self.sock = socket.create_server(("127.0.0.1", port))
        self.port = self.sock.getsockname()[1]
        self.tls, self.implicit, self.replies, self.starttls = tls, implicit, replies or {}, starttls
        self.commands, self.mails, self.on_mail = [], [], on_mail

    def start(self):
        threading.Thread(target=self.serve, daemon=True).start()
        return self

    def serve(self):
        while True:
            conn, _ = self.sock.accept()
            try:
                self.session(conn)
            except (OSError, ssl.SSLError) as e:
                self.commands.append(f"ERROR {e}")
            finally:
                conn.close()

    def session(self, conn):
        secure = self.implicit
        if secure:
            conn = self.tls.wrap_socket(conn, server_side=True)
        f = conn.makefile("rb")

        def say(text):
            # Gửi từng byte: client đọc thiếu vòng lặp sẽ hỏng ngay ở đây.
            for b in (text + "\r\n").encode():
                conn.sendall(bytes([b]))

        say("220 debug ESMTP")
        rcpt = None
        while line := f.readline():
            text = line.decode("latin-1").rstrip("\r\n")
            verb = text.split(" ")[0].split(":")[0].upper()
            self.commands.append(text)
            if verb in self.replies:
                say(self.replies[verb])
            elif verb == "EHLO":
                say("250-debug")
                if self.tls and self.starttls and not secure:
                    say("250-STARTTLS")
                say("250 SIZE 10000000")
            elif verb == "STARTTLS" and self.tls:
                say("220 ready")
                conn = self.tls.wrap_socket(conn, server_side=True)
                f, secure = conn.makefile("rb"), True
            elif verb == "AUTH":
                say("235 ok")
            elif verb in ("MAIL", "RCPT"):
                rcpt = text if verb == "RCPT" else rcpt
                say("250 ok")
            elif verb == "DATA":
                say("354 go")
                body = []
                while (row := f.readline()) not in (b".\r\n", b""):
                    body.append(row[1:] if row.startswith(b".") else row)  # gỡ dot stuffing
                data = b"".join(body)
                if "END" in self.replies:
                    say(self.replies["END"])
                    continue
                self.mails.append((rcpt, data))
                if self.on_mail:
                    self.on_mail(rcpt, data)
                say("250 queued")
            elif verb == "QUIT":
                say("221 bye")
                return
            else:
                say("502 unknown")


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 1025
    folder = sys.argv[2] if len(sys.argv) > 2 else "mails"
    os.makedirs(folder, exist_ok=True)

    def save(rcpt, data):
        path = os.path.join(folder, f"{len(os.listdir(folder)) + 1:04d}.eml")
        with open(path, "wb") as out:
            out.write(data)
        print(f"{rcpt} -> {path} ({len(data)} byte)", flush=True)

    server = DebugSMTP(port, on_mail=save)
    print(f"SMTP debug 127.0.0.1:{server.port}, lưu thư vào {folder}/", flush=True)
    try:
        server.serve()
    except KeyboardInterrupt:
        pass
