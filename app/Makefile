# ==============================================================================
# Makefile - Ứng dụng desktop LTM Flight (GTK4 + C)
# Cách build thay thế cho Meson, cùng kiểu Makefile của các bài tập môn Lập trình mạng.
# Chạy trong MSYS2 UCRT64 (Windows) hoặc Linux có gtk4 + json-glib.
#
#   make            biên dịch ra ./ltm-flight(.exe)
#   make run        biên dịch rồi chạy
#   make clean      xóa file trung gian
# ==============================================================================

CC      = gcc
PKGS    = gtk4 json-glib-1.0
CFLAGS  = -std=c11 -Wall -Wextra -g -Isrc $(shell pkg-config --cflags $(PKGS))
LDLIBS  = $(shell pkg-config --libs $(PKGS)) -lpthread

# Windows cần thư viện Winsock
ifeq ($(OS),Windows_NT)
    LDLIBS += -lws2_32
    TARGET  = ltm-flight.exe
else
    TARGET  = ltm-flight
endif

# Mỗi chức năng một file .c (xem bảng thư mục trong src/core/app.h)
SRCS = src/main.c \
       src/core/app.c \
       src/net/net_client.c src/net/request.c \
       src/util/json_util.c src/util/format.c \
       src/ui/widgets.c \
       src/pages/hero_media.c src/pages/home_page.c src/pages/auth_page.c \
       src/pages/account_page.c src/pages/flights_page.c src/pages/tickets_page.c \
       src/pages/notify_page.c \
       src/booking/booking_draft.c src/booking/booking_flow.c src/booking/step_flight.c \
       src/booking/step_passengers.c src/booking/step_seats.c src/booking/step_payment.c \
       src/booking/step_done.c src/booking/ticket_view.c \
       src/booking/ticket_export.c

# Ảnh/CSS được nhúng vào chương trình bằng GResource
RES_XML = resources/ltm.gresource.xml
RES_C   = build-make/ltm-resources.c
OBJS    = $(SRCS:src/%.c=build-make/%.o) build-make/ltm-resources.o
HEADERS = $(wildcard src/*/*.h)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDLIBS)

build-make/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(RES_C): $(RES_XML) $(wildcard resources/*)
	@mkdir -p build-make
	glib-compile-resources --sourcedir=resources --generate-source --target=$@ $<

build-make/ltm-resources.o: $(RES_C)
	$(CC) $(CFLAGS) -c $< -o $@

run: $(TARGET)
	./$(TARGET)

clean:
	rm -rf build-make $(TARGET)

.PHONY: all run clean
