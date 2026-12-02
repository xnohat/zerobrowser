# zerobrowser — notes for Claude Code

To run and control the browser yourself, use `tools/zbctl.py` (installed as `/usr/bin/zbctl` by the deb; the user-level skill `~/.claude/skills/zerobrowser` teaches other projects to use it) (run it with no arguments for the full command list):

```
tools/zbctl.py start [--screen] [URL]   # off-screen by default; --screen draws on the real LCD
tools/zbctl.py shot /tmp/ui.png         # whole UI as the user sees it, then Read the PNG
tools/zbctl.py keys 'f<wait1>'          # press keys like the user (tokens: see tools/zbtest.py)
tools/zbctl.py goto URL | text | eval 'JS' | click SELECTOR | type 'txt' | pageshot OUT.png
tools/zbctl.py stop                     # always stop when done
```

- `start` kills any running zerobrowser/Chromium first, including one the user has open.
- Use `keys` + `shot` to test zerobrowser's own UI. Use the CDP commands only to set up or inspect the page.
- RAM is tight (446 MB). The run-test.sh watchdog kills the browser if memory runs low. Do not run two copies.
- Rebuild with `make` before testing C changes.
