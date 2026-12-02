CC      ?= gcc
CFLAGS  ?= -Os -Wall -Wextra -Wno-unused-parameter -Wno-format-zero-length -ffunction-sections -fdata-sections
LDFLAGS ?= -Wl,--gc-sections
VERSION  = $(shell sed -n 's/.*ZB_VERSION "\(.*\)"/\1/p' src/zb.h)
APPDIR   = /usr/share/APPLaunch
OBJ      = src/main.o src/cdp.o src/json.o src/img.o src/video.o src/fb.o src/input.o src/wide.o src/fonts.o src/clip.o src/qr.o src/http.o src/vnime.o

zerobrowser: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) -ldl
	strip $@

src/%.o: src/%.c src/zb.h src/vnime.h src/vnkeys.h
	$(CC) $(CFLAGS) -c -o $@ $<

src/http.o: src/page.h

src/page.h: src/page.html
	python3 -c 'import sys; d=open("src/page.html","rb").read(); print("static const char zb_page[] = {" + ",".join(str(b) for b in d) + ",0};")' > $@

install: zerobrowser
	install -D -m 755 zerobrowser $(DESTDIR)$(APPDIR)/bin/zerobrowser
	install -D -m 644 assets/zerobrowser.desktop $(DESTDIR)$(APPDIR)/applications/zerobrowser.desktop
	install -D -m 644 assets/zerobrowser.png $(DESTDIR)$(APPDIR)/share/images/zerobrowser.png
	install -d $(DESTDIR)/usr/bin
	ln -sf $(APPDIR)/bin/zerobrowser $(DESTDIR)/usr/bin/zerobrowser
	install -D -m 755 tools/zbctl.py $(DESTDIR)$(APPDIR)/share/zerobrowser/tools/zbctl.py
	install -D -m 755 tools/zbtest.py $(DESTDIR)$(APPDIR)/share/zerobrowser/tools/zbtest.py
	install -D -m 755 tools/run-test.sh $(DESTDIR)$(APPDIR)/share/zerobrowser/tools/run-test.sh
	ln -sf $(APPDIR)/share/zerobrowser/tools/zbctl.py $(DESTDIR)/usr/bin/zbctl

uninstall:
	rm -f $(APPDIR)/bin/zerobrowser $(APPDIR)/applications/zerobrowser.desktop \
	      $(APPDIR)/share/images/zerobrowser.png /usr/bin/zerobrowser /usr/bin/zbctl
	rm -rf $(APPDIR)/share/zerobrowser

deb: zerobrowser
	rm -rf build/deb
	$(MAKE) install DESTDIR=build/deb
	install -d build/deb/DEBIAN
	printf 'Package: zerobrowser\nVersion: $(VERSION)\nArchitecture: arm64\nMaintainer: zerobrowser\nDepends: libc6, chromium-headless-shell, libturbojpeg0, ffmpeg\nRecommends: yt-dlp, libqrencode4, python3, python3-pil\nSection: web\nPriority: optional\nDescription: Keyboard web browser for the M5 CardputerZero\n Low-memory browser for a 320x170 screen: Chromium headless engine, keyboard\n pointer, link hints, tabs that sleep when unused, a native video player,\n drag and drop, file upload and a QR-linked web clipboard (text and files) shared with zeroterm.\n .\n zbctl: start and control the browser from scripts or Claude Code (DevTools on localhost).\n' > build/deb/DEBIAN/control
	dpkg-deb --build --root-owner-group build/deb zerobrowser_$(VERSION)_arm64.deb

clean:
	rm -f zerobrowser src/*.o src/page.h
	rm -rf build

.PHONY: install uninstall deb clean
