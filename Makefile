CC      ?= gcc
CFLAGS  ?= -Os -Wall -Wextra -Wno-unused-parameter -Wno-format-zero-length -ffunction-sections -fdata-sections
LDFLAGS ?= -Wl,--gc-sections
VERSION  = $(shell sed -n 's/.*ZB_VERSION "\(.*\)"/\1/p' src/zb.h)
APPDIR   = /usr/share/APPLaunch
OBJ      = src/main.o src/cdp.o src/json.o src/img.o src/video.o src/fb.o src/input.o src/wide.o src/fonts.o

zerobrowser: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) -ldl
	strip $@

src/%.o: src/%.c src/zb.h
	$(CC) $(CFLAGS) -c -o $@ $<

install: zerobrowser
	install -D -m 755 zerobrowser $(DESTDIR)$(APPDIR)/bin/zerobrowser
	install -D -m 644 assets/zerobrowser.desktop $(DESTDIR)$(APPDIR)/applications/zerobrowser.desktop
	install -D -m 644 assets/zerobrowser.png $(DESTDIR)$(APPDIR)/share/images/zerobrowser.png
	install -d $(DESTDIR)/usr/bin
	ln -sf $(APPDIR)/bin/zerobrowser $(DESTDIR)/usr/bin/zerobrowser

uninstall:
	rm -f $(APPDIR)/bin/zerobrowser $(APPDIR)/applications/zerobrowser.desktop \
	      $(APPDIR)/share/images/zerobrowser.png /usr/bin/zerobrowser

deb: zerobrowser
	rm -rf build/deb
	$(MAKE) install DESTDIR=build/deb
	install -d build/deb/DEBIAN
	printf 'Package: zerobrowser\nVersion: $(VERSION)\nArchitecture: arm64\nMaintainer: zerobrowser\nDepends: libc6, chromium-headless-shell, libturbojpeg0, ffmpeg\nRecommends: yt-dlp\nSection: web\nPriority: optional\nDescription: Keyboard web browser for the M5 CardputerZero\n Low-memory browser for a 320x170 screen: Chromium headless engine, keyboard\n pointer, link hints, tabs that sleep when unused and a native video player.\n' > build/deb/DEBIAN/control
	dpkg-deb --build --root-owner-group build/deb zerobrowser_$(VERSION)_arm64.deb

clean:
	rm -f zerobrowser src/*.o
	rm -rf build

.PHONY: install uninstall deb clean
