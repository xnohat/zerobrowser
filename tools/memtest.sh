#!/bin/bash
# Measure chromium-headless-shell PSS+swap while loading a URL.  usage: memtest.sh URL [extra flags]
P=/tmp/zbtest; pkill -f "user-data-dir=$P" ; sleep 1; rm -rf $P
/usr/lib/chromium/chromium-headless-shell --no-sandbox --no-zygote --user-data-dir=$P --window-size=320,158 \
 --in-process-gpu --renderer-process-limit=1 --process-per-site --disable-gpu --disable-software-rasterizer \
 --enable-low-end-device-mode --disable-features=site-per-process,IsolateOrigins,Translate,OptimizationHints,MediaRouter,BackForwardCache \
 --enable-features=NetworkServiceInProcess2 --disable-dev-shm-usage --js-flags="$JSF" \
 --remote-debugging-port=9333 $2 "$1" >/tmp/zbtest.log 2>&1 &
s=$(date +%s)
for i in $(seq 60); do t=$(curl -s localhost:9333/json/list | grep -m1 '"title": "[^"]'); [ -n "$t" ] && break; sleep 1; done
echo "loaded $(( $(date +%s)-s ))s $t"; sleep 4
t=0; for p in $(pgrep -f "chromium-headless-shel[l]"); do v=$(awk '/^Pss:/{print $2}' /proc/$p/smaps_rollup); w=$(awk '/^Swap:/{print $2}' /proc/$p/smaps_rollup); echo "$p pss=$v swap=$w $(tr '\0' ' ' </proc/$p/cmdline | grep -o -- '--type=[a-z-]*')"; t=$((t+v+w)); done; echo "TOTAL KB $t"
pkill -f "user-data-dir=$P"
