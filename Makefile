CC ?= gcc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -std=c11 -D_GNU_SOURCE $(shell $(PKG_CONFIG) --cflags wayland-client)
LDFLAGS ?=
LDFLAGS += $(shell $(PKG_CONFIG) --libs wayland-client)

SRC_DIR = src
GEN_DIR = build
WAYLAND_PROTOCOLS_DIR = $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
PROTO_XML = protocols/wlr-layer-shell-unstable-v1.xml
PROTO_H = $(GEN_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h
PROTO_C = $(GEN_DIR)/wlr-layer-shell-unstable-v1-protocol.c
XDG_XML = $(WAYLAND_PROTOCOLS_DIR)/stable/xdg-shell/xdg-shell.xml
XDG_H = $(GEN_DIR)/xdg-shell-client-protocol.h
XDG_C = $(GEN_DIR)/xdg-shell-protocol.c
SRC = $(wildcard $(SRC_DIR)/*.c)
OBJ = $(patsubst $(SRC_DIR)/%.c,$(GEN_DIR)/%.o,$(SRC)) \
      $(GEN_DIR)/wlr-layer-shell-unstable-v1-protocol.o \
      $(GEN_DIR)/xdg-shell-protocol.o
TARGET = roundframe

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

$(GEN_DIR):
	mkdir -p $@

$(PROTO_H): $(PROTO_XML) | $(GEN_DIR)
	wayland-scanner client-header $< $@

$(PROTO_C): $(PROTO_XML) | $(GEN_DIR)
	wayland-scanner private-code $< $@

$(XDG_H): $(XDG_XML) | $(GEN_DIR)
	wayland-scanner client-header $< $@

$(XDG_C): $(XDG_XML) | $(GEN_DIR)
	wayland-scanner private-code $< $@

$(GEN_DIR)/%.o: $(SRC_DIR)/%.c $(SRC_DIR)/roundframe.h $(PROTO_H) | $(GEN_DIR)
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $< -o $@

$(GEN_DIR)/wlr-layer-shell-unstable-v1-protocol.o: $(PROTO_C) $(PROTO_H) | $(GEN_DIR)
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $< -o $@

$(GEN_DIR)/xdg-shell-protocol.o: $(XDG_C) $(XDG_H) | $(GEN_DIR)
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $< -o $@

clean:
	rm -rf $(GEN_DIR) $(TARGET)
