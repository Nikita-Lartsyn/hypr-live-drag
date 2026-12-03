CXX ?= g++
PKG_CONFIG ?= pkg-config
PREFIX ?= $(HOME)/.local
PLUGIN_DIR ?= $(PREFIX)/share/hypr/plugins/live-drag

PLUGIN := build/live-drag.so
HYPRLAND_CFLAGS = $(shell $(PKG_CONFIG) --cflags hyprland)

.PHONY: all install
all: $(PLUGIN)

$(PLUGIN): src/plugin.cpp Makefile
	$(PKG_CONFIG) --exists hyprland
	mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(HYPRLAND_CFLAGS) -std=c++23 -O2 -fPIC -shared $< $(LDFLAGS) -o $@

install: $(PLUGIN)
	install -Dm755 $(PLUGIN) "$(DESTDIR)$(PLUGIN_DIR)/live-drag.so"
