# zerobrowser

A keyboard-driven web browser for the **M5 CardputerZero** (320x170 screen, 446 MB RAM, Debian 13 arm64).

- **Real web engine.** Pages are rendered by `chromium-headless-shell` and streamed to the screen, so modern sites (YouTube, Gmail, Facebook, ...) work.
- **No mouse or touch needed.** You move an on-screen pointer with the keyboard. You can also click links by typing short letter labels ("hints").
- **Low memory.** By default only the active tab keeps a live renderer. Other tabs sleep as plain URLs and wake up when you switch to them.
- **Native video player.** YouTube and other video pages play full-screen through `yt-dlp` + `ffmpeg`, with sound. This is much lighter than playing video inside Chromium.
- **Help is always on screen.** A small bar at the bottom shows the keys that work right now, with icons.

[Tiếng Việt ở bên dưới](#tiếng-việt)

---

## English

### 1. Requirements

| | |
|---|---|
| Device | M5 CardputerZero (CM0), or any arm64 Debian 13 board with a 320x170 RGB565 framebuffer |
| Packages | `chromium-headless-shell`, `libturbojpeg0`, `ffmpeg` |
| Optional (video) | `yt-dlp` (the browser installs and updates its own copy), `nodejs` (needed by yt-dlp for YouTube) |
| Audio | PulseAudio / PipeWire-pulse (video sound) |

### 2. Install

#### Option A: install the .deb package (recommended)

Download the latest `zerobrowser_X.Y.Z_arm64.deb` from [Releases](https://github.com/xnohat/zerobrowser/releases), copy it to the device, then:

```sh
sudo apt update
sudo apt install ./zerobrowser_*_arm64.deb     # pulls chromium-headless-shell, ffmpeg, libturbojpeg0
```

The package installs:

- `/usr/share/APPLaunch/bin/zerobrowser` (the program)
- `/usr/share/APPLaunch/applications/zerobrowser.desktop` + icon, so **ZeroBrowser** appears in the CardputerZero launcher
- `/usr/bin/zerobrowser` (so you can run it from a terminal)

#### Option B: build from source on the device

```sh
sudo apt install build-essential git chromium-headless-shell libturbojpeg0 ffmpeg
git clone https://github.com/xnohat/zerobrowser.git
cd zerobrowser
make                 # builds ./zerobrowser
sudo make install    # or: make deb && sudo apt install ./zerobrowser_*_arm64.deb
```

The program is plain C with no build-time library dependencies. `libturbojpeg` is loaded at runtime.

#### Video support (YouTube)

Video needs a recent `yt-dlp`, because YouTube changes often and the Debian package is usually too old. You don't have to do anything:

- On the first video, and then once a week, zerobrowser downloads or updates `~/.local/bin/yt-dlp` by itself. It shows "Updating yt-dlp..." while it does this.
- If a video fails to resolve, it forces an update and tries again once.
- YouTube also needs a JavaScript runtime. Install Node.js: `sudo apt install nodejs`.

To install yt-dlp manually instead:

```sh
mkdir -p ~/.local/bin
curl -L https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp -o ~/.local/bin/yt-dlp
chmod +x ~/.local/bin/yt-dlp
```

### 3. Starting

- Pick **ZeroBrowser** in the launcher, or
- from a terminal: `zerobrowser` or `zerobrowser https://example.com`
- `zerobrowser --version`, `zerobrowser --help`

**Memory tip:** the device has only ~446 MB RAM. Close other heavy programs (for example Claude Code or another browser) before browsing. The top-right corner of the screen shows free memory in MB. It turns red when memory is low. Menu → *Free memory now* releases memory right away.

### 4. Screen layout

```
+------------------------------------------------+
| 1/3  Page title / toast messages   TYPE  | 142M|  <- top bar: tab number, title, mode, free RAM
|                                                |
|            web page (with pointer)             |
|                                                |
| [FXZC]+ [Enter]click [J/K]scroll [Tab]links ...|  <- key help bar (changes with what you are doing)
+------------------------------------------------+
```

The key help bar can be turned off in the menu (**M** → *Key help bar at bottom*). Full-screen mode (**A**) hides both bars.

### 5. Using the browser

#### Pointer (works like a mouse)

| Key | Action |
|---|---|
| `F` `X` `Z` `C` | move the pointer up / down / left / right (also Fn + arrows) |
| `Shift` + `F/X/Z/C` | move fast |
| `Enter` | click |
| `Shift+Enter` | open the link under the pointer in a new tab |
| `I` | click and start typing into the field (search boxes, forms) |
| `Esc` | stop typing / close a list / stop loading |
| `Alt+D` | drag and drop: hold the button down, move the pointer, `Enter` drop, `Esc` cancel |
| `Alt+U` | pick a file and drop it on the page where the pointer is |

Pushing the pointer against the edge of the screen keeps scrolling the page.

**Drag and drop** works for sliders, maps, sortable lists and normal HTML drag-and-drop. The top bar shows **DRAG**; the pointer turns blue once the page has started a real drag.

#### Uploading files

When a page asks for a file (an "Upload" / "Choose file" button), a file list opens instead of a dialog, starting in `~/Downloads`.
`Enter` open a folder / choose the file, `Space` mark several files, `Bksp` parent folder, `.` show hidden files, `~` home folder, `Q` send the file from your phone instead (web clipboard), `Esc` cancel.
`Alt+U` opens the same list when no upload is waiting; the chosen file is dropped on the page under the pointer (for drop zones such as "Drag files here").

#### Typing into a page

After you click a text field (or press `I`), the top bar shows a green **TYPE** badge. Everything you type goes to the page.
`Enter` sends, `Esc` stops typing, `Ctrl+A/C/X/V/Z` select all / copy / cut / paste / undo.

#### Scrolling

| Key | Action |
|---|---|
| `J` / `K` | scroll down / up |
| `H` / `L` | scroll left / right |
| `Space` / `Shift+Space` | page down / up (also Fn+L / Fn+M) |
| Fn+K / Fn+N | top / bottom of the page |

While the page scrolls, a thin bar on the right edge shows where you are in the page. It hides again after about a second.

#### Clicking links without the pointer ("hints")

Press `Tab` (or `G`). Every link and button gets a small yellow tag with letters. Type those letters to click. `Shift+G` opens the chosen link in a new tab. `Bksp` erases a letter, and `Esc` cancels.

#### Addresses, search, history

| Key | Action |
|---|---|
| `O` | type an address or search words (`Ctrl+L` too) |
| `T` | same, but opens in a new tab |
| `Bksp` / `Shift+Bksp` | back / forward |
| `R` | reload (`Shift+R` = hard reload) |
| `S` or `/` | find text in the page (Enter next, Shift+Enter previous) |
| `U` | history |
| `B` / `Shift+B` | bookmark this page / list bookmarks |
| `Shift+H` | go home |

In the address box: `Enter` go, `Shift+Enter` open in a new tab, Fn+F/X pick a suggestion, `Tab` copy the suggestion into the box, `Esc` cancel.

#### Tabs

| Key | Action |
|---|---|
| `E` | list of tabs |
| `N` / `P` | next / previous tab |
| `1`-`9` | jump to tab number |
| `W` | close tab |
| `Shift+U` | reopen the last closed tab |

In the tab list (`E`): `Enter` open, `W` close, `N` new, `D` duplicate, `Shift+F` / `Shift+X` move the tab up / down.
The menu (`M`) also has **Duplicate tab**, **Move tab left/right** and **Close other tabs**.

#### Select, copy and paste

| Key | Action |
|---|---|
| `V` | select mode: the pointer becomes a text cursor |
| `V` or `Space` (in select mode) | mark where the selection starts; then move the pointer to extend it |
| `W` / `P` / `A` (in select mode) | select the word / paragraph under the pointer / the whole page |
| `Enter` or `Y` (in select mode) | copy. With nothing selected it copies the text block under the pointer |
| `Ctrl+C` | copy the selected text (also inside text fields while typing) |
| `Ctrl+V` or `Alt+V` | paste into the focused text field (also works in the address and find bars) |
| `Alt+C` | clipboard history: `Enter` paste, `O` open as address (`Shift+O` new tab), `C` make current, `W` delete |
| `Alt+Q` | web clipboard: shows a QR code for your phone |

The menu also has **Copy link under pointer** and **Copy page URL**.

The clipboard is **shared with zeroterm** (same store, `~/.local/share/zeroterm/clip`), so text copied in the browser can be pasted in the terminal with Alt+V and the other way round. `ztcopy` / `ztpaste` work with it too.

### Vietnamese typing

Vietnamese typing comes from **vnimed**, the system-wide input method for the CardputerZero (package `vnimed`, source github.com/xnohat/vnime). zerobrowser has no engine of its own: it shows vnimed's state and passes its text to page fields, the address bar and the find bar.

| Key | Action |
|---|---|
| `Alt+Z` | Vietnamese input on / off via vnimed (a red `VN` / `VNI` pill shows in the top bar) |
| `Alt+K` | switch Telex ↔ VNI via vnimed (turns it on) |

Telex: `aa` â, `aw` ă, `ee` ê, `oo` ô, `ow` ơ, `uw` / `w` ư, `uow` ươ, `dd` đ; tones `s f r x j`, `z` removes. VNI: `6` â ê ô, `7` ơ ư, `8` ă, `9` đ; tones `1`–`5`, `0` removes.

**Web clipboard:** press `Alt+Q`, scan the QR code with a phone on the same Wi-Fi. The page lets you send text from the phone to the device clipboard, copy device clipboard entries to the phone, or **type straight into the focused field of the page** (handy for passwords and long links).
It can also **send files** (tap to choose, or drag and drop them onto the page from a computer, up to 1 GB each). Files are saved in `~/Downloads`. **Send to device** also attaches them to a page that is waiting for a file (the phone page says so); **Drop on page at pointer** drops them on the page under the pointer. The **Downloads on the device** list lets you save any file from `~/Downloads` (for example something the browser just downloaded) to the phone. `Esc` closes the QR screen and the server keeps running (`WEB` in the top bar); `X` on the QR screen or **Stop web clipboard** in the menu stops it. It stops by itself after 10 minutes without page activity. Port 8090 (8091-8099 if taken). Needs `libqrencode4` for the QR picture.

#### View

| Key | Action |
|---|---|
| `=` / `-` | zoom in (bigger text) / zoom out (more of the page) |
| `Ctrl+0` | reset zoom |
| `A` | full screen on/off |
| `D` | desktop / mobile version of the site |
| `M` (or Fn+H) | menu with every command and setting |
| `?` | full keyboard help |
| `Q` | quit |

#### Menu settings (`M`)

- **JavaScript on/off (tab)**: makes heavy sites lighter.
- **YouTube native player on/off**: when on, opening a YouTube video starts the native player automatically.
- **Live tabs kept in RAM**: 1-6. More tabs switch faster but use more memory.
- **Search engine**: Bing, DuckDuckGo, Google or Startpage.
- **Free memory now**, **Clear caches**.
- **Set this page as home**.
- **Key help bar at bottom**: show or hide the key help bar.

### 6. Watching video

On a YouTube video page, press **`Y`** (or just open the video if *YouTube native player* is on). The player shows "Loading video..." while it finds the stream. On this small CPU the first picture can take 10-40 seconds.

| Key | Action |
|---|---|
| `Space` (or `Enter`) | pause / play. A big ▶ is shown while paused |
| `Z` / `C` (or ← / →) | back / forward 10 s |
| `X` / `F` (or ↓ / ↑) | back / forward 1 min |
| `0` / Fn+K | restart from the beginning |
| `I` | keep the control bar visible |
| `Esc` / `Bksp` / `Q` | exit back to the page |

The control bar appears for a few seconds when the video starts, and again whenever you press a key. "Buffering..." means the player is waiting for the network. If the connection drops, playback reconnects by itself and continues from the same spot.

### 7. Files

| Path | Contents |
|---|---|
| `~/.config/zerobrowser/` | settings, bookmarks, history, Chromium profile (cookies, logins) |
| `~/.local/share/zerobrowser/` | logs (`yt-dlp.log`, `ffmpeg.log`, `yt-dlp-update.log`) |
| `~/Downloads/` | downloaded files |
| `~/.local/bin/yt-dlp` | yt-dlp kept up to date by the browser |

### 8. Troubleshooting

| Problem | Fix |
|---|---|
| "cannot start chromium" | `sudo apt install chromium-headless-shell` |
| "libturbojpeg.so.0 not found" | `sudo apt install libturbojpeg0` |
| Page says "Crashed" | out of memory. Press `R` to reload. Close other programs and keep *Live tabs* at 1 |
| Video: "Cannot play this video" | check `~/.local/share/zerobrowser/yt-dlp.log`. Make sure the device is online and `node` is installed. Delete `~/.local/share/zerobrowser/ytdlp-updated` to force a yt-dlp update |
| Video has no sound | check that PulseAudio/PipeWire is running and the volume is up |
| Everything is slow | the device is short on RAM. Watch the number in the top-right corner |

#### Environment variables (advanced / testing)

| Variable | Meaning |
|---|---|
| `ZB_FB` | framebuffer device or plain file (default `/dev/fb0`) |
| `ZB_INPUT` | extra input: a FIFO of key bytes (used by `tools/run-test.sh`) |
| `ZB_CHROME`, `ZB_CHROME_FLAGS`, `ZB_CHROME_LOG` | Chromium binary, extra flags, log file |
| `ZB_YTDLP` | use this yt-dlp binary and turn off auto-update |
| `ZB_HWDEC=0` | never try the hardware H.264 decoder |
| `ZB_CDP_PORT` | also open Chromium DevTools on `127.0.0.1:PORT` and write the active tab to `/tmp/zerobrowser-cdp`. Off by default: any local program could control the page. |

### 9. Development

- `src/main.c`: UI, tabs, keys. `src/cdp.c`: Chromium DevTools pipe. `src/video.c`: video player. `src/fb.c`: drawing. `src/input.c`: keyboard.
- `tools/run-test.sh [-t SECONDS] [URL]` runs the browser off-screen with a fake framebuffer (`/tmp/zbfb`) and FIFO keyboard (`/tmp/zbin`). A watchdog kills it before the device runs out of memory.
- `tools/zbtest.py keys '<keys>'` sends keys. `tools/zbtest.py shot out.png` takes a screenshot.
- `tools/zbctl.py` lets scripts (or Claude Code) start the browser and control it: `start [--screen] [URL]`, `stop`, `shot`, `keys`, plus CDP commands on the tab on screen (`goto`, `text`, `eval`, `click`, `type`, `pageshot`, `cdp`). Run it with no arguments for help.
- `make deb` builds the Debian package. The version is `ZB_VERSION` in `src/zb.h`.

---

## Tiếng Việt

zerobrowser là trình duyệt web điều khiển hoàn toàn bằng bàn phím cho **M5 CardputerZero** (màn hình 320x170, RAM 446 MB, Debian 13 arm64).

- **Engine web thật.** Trang web do `chromium-headless-shell` vẽ rồi truyền lên màn hình, nên các trang hiện đại (YouTube, Gmail, Facebook...) đều chạy được.
- **Không cần chuột hay cảm ứng.** Bạn di một con trỏ trên màn hình bằng phím. Cũng có thể bấm link bằng cách gõ các chữ cái ngắn hiện trên nhãn vàng.
- **Tiết kiệm RAM.** Mặc định chỉ tab đang xem được chạy thật. Các tab khác "ngủ" dưới dạng địa chỉ và tự thức dậy khi bạn chuyển sang.
- **Trình phát video riêng.** YouTube và các trang video khác phát toàn màn hình qua `yt-dlp` + `ffmpeg`, có tiếng. Cách này nhẹ hơn nhiều so với phát trong Chromium.
- **Luôn có hướng dẫn trên màn hình.** Thanh nhỏ ở dưới cùng hiện các phím dùng được lúc đó, kèm icon.

### 1. Yêu cầu

| | |
|---|---|
| Thiết bị | M5 CardputerZero (CM0), hoặc board arm64 Debian 13 có framebuffer RGB565 320x170 |
| Gói bắt buộc | `chromium-headless-shell`, `libturbojpeg0`, `ffmpeg` |
| Tuỳ chọn (video) | `yt-dlp` (trình duyệt tự cài và tự cập nhật bản riêng), `nodejs` (yt-dlp cần để xem YouTube) |
| Âm thanh | PulseAudio / PipeWire-pulse |

### 2. Cài đặt

#### Cách A: cài gói .deb (khuyên dùng)

Tải file `zerobrowser_X.Y.Z_arm64.deb` mới nhất ở mục [Releases](https://github.com/xnohat/zerobrowser/releases), chép vào máy rồi chạy:

```sh
sudo apt update
sudo apt install ./zerobrowser_*_arm64.deb     # tự cài kèm chromium-headless-shell, ffmpeg, libturbojpeg0
```

Sau khi cài:

- **ZeroBrowser** xuất hiện trong launcher của CardputerZero (kèm icon).
- Có lệnh `zerobrowser` để chạy từ terminal.

#### Cách B: tự build trên máy

```sh
sudo apt install build-essential git chromium-headless-shell libturbojpeg0 ffmpeg
git clone https://github.com/xnohat/zerobrowser.git
cd zerobrowser
make                 # tạo file ./zerobrowser
sudo make install    # hoặc: make deb && sudo apt install ./zerobrowser_*_arm64.deb
```

#### Hỗ trợ video (YouTube)

YouTube thay đổi liên tục nên cần `yt-dlp` bản mới, bản trong Debian thường đã cũ. Bạn không cần làm gì:

- Lần đầu xem video, và sau đó mỗi tuần một lần, zerobrowser tự tải hoặc cập nhật `~/.local/bin/yt-dlp`. Trong lúc đó màn hình hiện "Updating yt-dlp...".
- Nếu không lấy được video, nó tự cập nhật yt-dlp rồi thử lại một lần.
- YouTube cần thêm JavaScript runtime. Cài Node.js: `sudo apt install nodejs`.

Nếu muốn tự cài yt-dlp bằng tay:

```sh
mkdir -p ~/.local/bin
curl -L https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp -o ~/.local/bin/yt-dlp
chmod +x ~/.local/bin/yt-dlp
```

### 3. Mở trình duyệt

- Chọn **ZeroBrowser** trong launcher, hoặc
- trong terminal gõ: `zerobrowser` hoặc `zerobrowser https://example.com`

**Mẹo RAM:** máy chỉ có khoảng 446 MB RAM. Hãy tắt các chương trình nặng khác (ví dụ Claude Code) trước khi lướt web. Góc trên bên phải màn hình hiện số MB RAM còn trống, chuyển màu đỏ khi sắp hết. Menu → *Free memory now* sẽ cho các tab nền "ngủ" để giải phóng RAM.

### 4. Bố cục màn hình

- **Thanh trên:** số thứ tự tab, tiêu đề trang (hoặc thông báo), chế độ (**TYPE** = đang gõ chữ, **HINT** = đang chọn link), RAM còn trống.
- **Giữa:** trang web và con trỏ.
- **Thanh dưới:** các phím đang dùng được, thay đổi theo việc bạn đang làm. Tắt được trong menu (**M** → *Key help bar at bottom*). Chế độ toàn màn hình (**A**) ẩn cả hai thanh.

### 5. Cách dùng

#### Con trỏ (giống chuột)

| Phím | Tác dụng |
|---|---|
| `F` `X` `Z` `C` | di con trỏ lên / xuống / trái / phải (hoặc Fn + phím mũi tên) |
| `Shift` + `F/X/Z/C` | di nhanh |
| `Enter` | click |
| `Shift+Enter` | mở link dưới con trỏ ở tab mới |
| `I` | click rồi gõ chữ vào ô (ô tìm kiếm, form) |
| `Esc` | thôi gõ / đóng danh sách / dừng tải trang |
| `Alt+D` | kéo thả: giữ nút chuột, di con trỏ, `Enter` thả, `Esc` huỷ |
| `Alt+U` | chọn một tệp rồi thả vào trang tại vị trí con trỏ |

Đẩy con trỏ chạm mép màn hình thì trang tự cuộn tiếp.

**Kéo thả** dùng được với thanh trượt, bản đồ, danh sách sắp xếp và kéo thả HTML thông thường. Thanh trên hiện **DRAG**; con trỏ chuyển màu xanh dương khi trang đã bắt đầu kéo thật.

#### Tải tệp lên (upload)

Khi trang yêu cầu chọn tệp (nút "Upload" / "Chọn tệp"), một danh sách tệp hiện ra thay cho hộp thoại, bắt đầu ở `~/Downloads`.
`Enter` mở thư mục / chọn tệp, `Space` đánh dấu nhiều tệp, `Bksp` lên thư mục cha, `.` hiện tệp ẩn, `~` thư mục nhà, `Q` gửi tệp từ điện thoại (web clipboard), `Esc` huỷ.
`Alt+U` mở cùng danh sách khi không có ô upload nào đang chờ; tệp được chọn sẽ thả vào trang tại con trỏ (cho các vùng "Kéo tệp vào đây").

#### Gõ chữ vào trang

Sau khi click vào ô nhập chữ (hoặc bấm `I`), thanh trên hiện nhãn xanh **TYPE**. Mọi phím bạn gõ sẽ đi vào trang.
`Enter` để gửi, `Esc` để thôi gõ. `Ctrl+A/C/X/V/Z` lần lượt là chọn hết / copy / cắt / dán / hoàn tác.

#### Cuộn trang

| Phím | Tác dụng |
|---|---|
| `J` / `K` | cuộn xuống / lên |
| `H` / `L` | cuộn trái / phải |
| `Space` / `Shift+Space` | xuống / lên một trang (hoặc Fn+L / Fn+M) |
| Fn+K / Fn+N | đầu / cuối trang |

Khi trang đang cuộn, một thanh mảnh ở mép phải cho biết bạn đang ở đâu trong trang. Khoảng một giây sau nó tự ẩn.

#### Bấm link bằng chữ cái (không cần con trỏ)

Bấm `Tab` (hoặc `G`). Mỗi link và nút bấm hiện một nhãn vàng có chữ cái, gõ đúng các chữ đó là click. `Shift+G` mở link đã chọn ở tab mới. `Bksp` xoá chữ vừa gõ, `Esc` để huỷ.

#### Địa chỉ, tìm kiếm, lịch sử

| Phím | Tác dụng |
|---|---|
| `O` | gõ địa chỉ web hoặc từ khoá tìm kiếm (hoặc `Ctrl+L`) |
| `T` | như trên nhưng mở ở tab mới |
| `Bksp` / `Shift+Bksp` | quay lại / tới trang sau |
| `R` | tải lại (`Shift+R` = tải lại hoàn toàn) |
| `S` hoặc `/` | tìm chữ trong trang (Enter: kết quả sau, Shift+Enter: kết quả trước) |
| `U` | lịch sử |
| `B` / `Shift+B` | lưu bookmark / xem bookmark |
| `Shift+H` | về trang chủ |

Trong ô địa chỉ: `Enter` để đi, `Shift+Enter` mở tab mới, Fn+F/X chọn gợi ý, `Tab` chép gợi ý vào ô, `Esc` để huỷ.

#### Tab

| Phím | Tác dụng |
|---|---|
| `E` | danh sách tab |
| `N` / `P` | tab sau / tab trước |
| `1`-`9` | nhảy tới tab số đó |
| `W` | đóng tab |
| `Shift+U` | mở lại tab vừa đóng |

Trong danh sách tab (`E`): `Enter` mở, `W` đóng, `N` tab mới, `D` nhân bản, `Shift+F` / `Shift+X` dời tab lên / xuống.
Menu (`M`) có thêm **Duplicate tab**, **Move tab left/right** và **Close other tabs** (đóng các tab khác).

#### Chọn, copy và dán

| Phím | Tác dụng |
|---|---|
| `V` | chế độ chọn: con trỏ thành con trỏ văn bản |
| `V` hoặc `Space` (khi đang chọn) | đánh dấu điểm bắt đầu; di con trỏ để mở rộng vùng chọn |
| `W` / `P` / `A` (khi đang chọn) | chọn từ / đoạn dưới con trỏ / cả trang |
| `Enter` hoặc `Y` (khi đang chọn) | copy. Nếu chưa chọn gì thì copy khối chữ dưới con trỏ |
| `Ctrl+C` | copy đoạn đang chọn (cả trong ô nhập khi đang gõ) |
| `Ctrl+V` hoặc `Alt+V` | dán vào ô đang nhập (dùng được cả ở ô địa chỉ và ô tìm) |
| `Alt+C` | lịch sử clipboard: `Enter` dán, `O` mở như địa chỉ (`Shift+O` tab mới), `C` đặt làm hiện tại, `W` xoá |
| `Alt+Q` | web clipboard: hiện mã QR cho điện thoại |

Menu còn có **Copy link under pointer** (copy link dưới con trỏ) và **Copy page URL** (copy địa chỉ trang).

Clipboard **dùng chung với zeroterm** (cùng kho `~/.local/share/zeroterm/clip`): copy trong trình duyệt rồi Alt+V trong terminal, và ngược lại. `ztcopy` / `ztpaste` cũng dùng chung.

### Gõ tiếng Việt

Gõ tiếng Việt do **vnimed** lo, bộ gõ toàn hệ thống của CardputerZero (gói `vnimed`, mã nguồn github.com/xnohat/vnime). zerobrowser không còn engine riêng: nó hiện trạng thái của vnimed và đưa chữ vào ô nhập của trang, ô địa chỉ và ô tìm.

| Phím | Tác dụng |
|---|---|
| `Alt+Z` | bật / tắt gõ tiếng Việt qua vnimed (thanh trên hiện ô đỏ `VN` / `VNI`) |
| `Alt+K` | đổi Telex ↔ VNI qua vnimed (đồng thời bật) |

Telex: `aa` â, `aw` ă, `ee` ê, `oo` ô, `ow` ơ, `uw` / `w` ư, `uow` ươ, `dd` đ; dấu `s f r x j`, `z` xoá dấu. VNI: `6` â ê ô, `7` ơ ư, `8` ă, `9` đ; dấu `1`–`5`, `0` xoá dấu.

**Web clipboard:** bấm `Alt+Q`, quét mã QR bằng điện thoại cùng mạng Wi-Fi. Trang web cho phép gửi chữ từ điện thoại vào clipboard của máy, copy các mục clipboard về điện thoại, hoặc **gõ thẳng vào ô đang nhập của trang** (tiện cho mật khẩu, link dài).
Trang cũng **gửi được tệp** (chạm để chọn, hoặc kéo thả tệp vào trang từ máy tính, tối đa 1 GB mỗi tệp). Tệp được lưu vào `~/Downloads`. **Gửi lên thiết bị** còn tự đính kèm vào trang đang chờ tệp (trang trên điện thoại có báo); **Thả vào trang tại con trỏ** thả tệp vào trang ngay dưới con trỏ. Danh sách **Tệp đã tải trên thiết bị** cho phép lưu bất kỳ tệp nào trong `~/Downloads` (ví dụ tệp trình duyệt vừa tải) về điện thoại. `Esc` đóng màn hình QR, server vẫn chạy (chữ `WEB` trên thanh trên cùng); bấm `X` ở màn hình QR hoặc **Stop web clipboard** trong menu để tắt. Tự tắt sau 10 phút không dùng. Cổng 8090 (8091-8099 nếu bị chiếm). Cần `libqrencode4` để vẽ mã QR.

#### Hiển thị

| Phím | Tác dụng |
|---|---|
| `=` / `-` | phóng to (chữ to hơn) / thu nhỏ (thấy nhiều trang hơn) |
| `Ctrl+0` | về mức zoom mặc định |
| `A` | bật/tắt toàn màn hình |
| `D` | chuyển bản web desktop / mobile |
| `M` (hoặc Fn+H) | menu chứa mọi lệnh và cài đặt |
| `?` | bảng hướng dẫn phím đầy đủ |
| `Q` | thoát |

#### Cài đặt trong menu (`M`)

- **JavaScript on/off (tab):** tắt JavaScript để trang nặng chạy nhẹ hơn.
- **YouTube native player on/off:** khi bật, mở video YouTube sẽ tự chạy bằng trình phát riêng.
- **Live tabs kept in RAM:** 1-6 tab giữ trong RAM. Nhiều hơn thì chuyển tab nhanh hơn nhưng tốn RAM hơn.
- **Search engine:** Bing, DuckDuckGo, Google hoặc Startpage.
- **Free memory now**, **Clear caches:** giải phóng RAM, xoá cache.
- **Set this page as home:** đặt trang hiện tại làm trang chủ.
- **Key help bar at bottom:** bật/tắt thanh nhắc phím.

### 6. Xem video

Ở trang video YouTube, bấm **`Y`** (hoặc chỉ cần mở video nếu *YouTube native player* đang bật). Màn hình hiện "Loading video..." trong lúc tìm luồng video. CPU của máy yếu nên hình đầu tiên có thể mất 10-40 giây.

| Phím | Tác dụng |
|---|---|
| `Space` (hoặc `Enter`) | dừng / phát tiếp. Khi dừng, giữa màn hình có nút ▶ to |
| `Z` / `C` (hoặc ← / →) | lùi / tới 10 giây |
| `X` / `F` (hoặc ↓ / ↑) | lùi / tới 1 phút |
| `0` / Fn+K | xem lại từ đầu |
| `I` | giữ thanh điều khiển luôn hiện |
| `Esc` / `Bksp` / `Q` | thoát về trang web |

Thanh điều khiển hiện vài giây khi video bắt đầu, và hiện lại mỗi khi bạn bấm phím. "Buffering..." nghĩa là đang chờ mạng. Nếu rớt mạng, trình phát tự kết nối lại và phát tiếp từ đúng chỗ đang xem.

### 7. Thư mục dữ liệu

| Đường dẫn | Nội dung |
|---|---|
| `~/.config/zerobrowser/` | cài đặt, bookmark, lịch sử, profile Chromium (cookie, đăng nhập) |
| `~/.local/share/zerobrowser/` | log (`yt-dlp.log`, `ffmpeg.log`, `yt-dlp-update.log`) |
| `~/Downloads/` | file tải về |
| `~/.local/bin/yt-dlp` | yt-dlp do trình duyệt tự cập nhật |

### 8. Xử lý sự cố

| Lỗi | Cách sửa |
|---|---|
| "cannot start chromium" | `sudo apt install chromium-headless-shell` |
| "libturbojpeg.so.0 not found" | `sudo apt install libturbojpeg0` |
| Trang báo "Crashed" | hết RAM. Bấm `R` để tải lại, tắt bớt chương trình khác, để *Live tabs* = 1 |
| Video báo "Cannot play this video" | xem `~/.local/share/zerobrowser/yt-dlp.log`, kiểm tra mạng và đã cài `node` chưa. Xoá file `~/.local/share/zerobrowser/ytdlp-updated` để buộc cập nhật yt-dlp |
| Video không có tiếng | kiểm tra PulseAudio/PipeWire có đang chạy và âm lượng |
| Mọi thứ chậm | máy thiếu RAM, xem con số ở góc trên bên phải |

---

## License

MIT. See [LICENSE](LICENSE).
