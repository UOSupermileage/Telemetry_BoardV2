# Build:   make            -> build/{ntrip_rtk,gpscmd,gpsview,can_reader}
# Test:    make test
# Install: sudo make install && sudo systemctl restart ntrip-rtk

CFLAGS   ?= -O2 -Wall -Wextra
override CFLAGS += -std=gnu11
CPPFLAGS += -Icommon -Igps
LDLIBS   += -lm
BUILD    := build
PREFIX   ?= /usr/local

COMMON := common/util.c common/serial.c
GPS    := gps/config.c gps/nmea.c gps/json.c gps/ntrip.c gps/tcp_server.c
HDRS   := $(wildcard common/*.h gps/*.h)

BINS := $(BUILD)/ntrip_rtk $(BUILD)/gpscmd $(BUILD)/gpsview $(BUILD)/can_reader

all: $(BINS)

$(BUILD):
	mkdir -p $@

$(BUILD)/ntrip_rtk: gps/main.c $(GPS) $(COMMON) $(HDRS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ gps/main.c $(GPS) $(COMMON) $(LDLIBS)

$(BUILD)/gpscmd: tools/gpscmd.c $(COMMON) $(HDRS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tools/gpscmd.c $(COMMON)

$(BUILD)/gpsview: tools/gpsview.c common/util.c common/util.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tools/gpsview.c common/util.c $(LDLIBS)

$(BUILD)/can_reader: can/can_reader.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ can/can_reader.c

$(BUILD)/test_nmea: tests/test_nmea.c gps/nmea.c gps/json.c $(HDRS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/test_nmea.c gps/nmea.c gps/json.c $(LDLIBS)

test: $(BUILD)/test_nmea
	$(BUILD)/test_nmea

install: all
	install -m 755 $(BINS) $(PREFIX)/bin/

clean:
	rm -rf $(BUILD)

.PHONY: all test install clean
