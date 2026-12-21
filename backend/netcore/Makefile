# Makefile cho netcore (tang mang viet bang C)
#   make        : bien dich cac cong cu va test vao thu muc bin/
#   make test   : chay test dong goi header (so khop voi phia Go)
#   make test-mail : test gui email qua SMTP server gia (can python3, openssl)
#   make clean  : xoa thu muc bin/
#
# Luu y: dung API POSIX (poll, MSG_NOSIGNAL...) nen bien dich tren Linux/WSL.

CC     = gcc
CFLAGS = -Wall -Wextra -g -Iinclude -pthread

BRIDGE_SRC = src/bridge/bridge.c

all: bin/bridge_cli bin/test_bridge bin/echo_server bin/echo_client bin/lossy_proxy bin/bridge_gateway

# mail_server can OpenSSL (sudo apt install libssl-dev). May chua cai thi bo qua, cac phan khac van build.
ifneq ($(wildcard /usr/include/openssl/ssl.h),)
all: bin/mail_server
else
$(warning Chua co libssl-dev: bo qua bin/mail_server (gui email))
endif

bin:
	mkdir -p bin

bin/bridge_cli: tools/bridge_cli.c $(BRIDGE_SRC) include/bridge.h | bin
	$(CC) $(CFLAGS) -o $@ tools/bridge_cli.c $(BRIDGE_SRC)

bin/test_bridge: tests/test_bridge.c $(BRIDGE_SRC) include/bridge.h | bin
	$(CC) $(CFLAGS) -o $@ tests/test_bridge.c $(BRIDGE_SRC)

ECHO_SRC = src/protocol/echo_transport.c

bin/echo_server: src/transport/echo_server.c $(ECHO_SRC) include/echo_transport.h | bin
	$(CC) $(CFLAGS) -o $@ src/transport/echo_server.c $(ECHO_SRC)

bin/echo_client: tools/echo_client.c $(ECHO_SRC) include/echo_transport.h | bin
	$(CC) $(CFLAGS) -o $@ tools/echo_client.c $(ECHO_SRC)

LOG_SRC = src/log/log.c

bin/bridge_gateway: src/transport/bridge_gateway.c $(ECHO_SRC) $(BRIDGE_SRC) $(LOG_SRC) include/echo_transport.h include/bridge.h include/log.h | bin
	$(CC) $(CFLAGS) -o $@ src/transport/bridge_gateway.c $(ECHO_SRC) $(BRIDGE_SRC) $(LOG_SRC)

MAIL_SRC = src/smtp/mail_server.c src/smtp/smtp.c $(BRIDGE_SRC) $(LOG_SRC)

bin/mail_server: $(MAIL_SRC) include/smtp.h include/bridge.h include/log.h | bin
	$(CC) $(CFLAGS) -o $@ $(MAIL_SRC) -lssl -lcrypto

bin/lossy_proxy: tools/lossy_proxy.c | bin
	$(CC) $(CFLAGS) -o $@ tools/lossy_proxy.c

test: bin/test_bridge
	./bin/test_bridge

test-mail: bin/mail_server
	python3 tests/test_mail_server.py

clean:
	rm -rf bin

.PHONY: all test test-mail clean
