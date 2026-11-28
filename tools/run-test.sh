#!/bin/bash
# Start zerobrowser off-screen (fake fb + FIFO keyboard) with a throwaway profile.
# A watchdog SIGKILLs the whole thing when RAM runs low or swap starts growing,
# so a test can never push the device into swap thrashing.
#   usage: run-test.sh [-t SECONDS] [URL]
LIFE=300
[ "$1" = -t ] && { LIFE=$2; shift 2; }
pkill -x zerobrowser; pkill -f "chromium-headless-[s]hell"; sleep 0.5
rm -f /tmp/zbin; mkfifo /tmp/zbin
export ZB_FB=/tmp/zbfb ZB_INPUT=/tmp/zbin ZB_CHROME_LOG=/tmp/zbchrome.log
export XDG_CONFIG_HOME=${XDG_CONFIG_HOME:-/home/pi/.cache/zbtest/cfg} XDG_DATA_HOME=${XDG_DATA_HOME:-/home/pi/.cache/zbtest/data}
cd "$(dirname "$0")/.."
./zerobrowser "$@" > /tmp/zb.out 2>&1 &
PID=$!
swap0=$(awk '/SwapFree/{print $2}' /proc/meminfo)
maj0=$(awk '/^pswpin/{print $2}' /proc/vmstat); hot=0
end=$(( $(date +%s) + LIFE ))
while kill -0 $PID 2>/dev/null; do
  avail=$(awk '/MemAvailable/{print $2}' /proc/meminfo)
  swap=$(awk '/SwapFree/{print $2}' /proc/meminfo)
  maj=$(awk '/^pswpin/{print $2}' /proc/vmstat)
  # swap-ins per 0.5 s: sustained > 2500 (~20 MB/s from zram) means the system is thrashing
  [ $(( maj - maj0 )) -gt 2500 ] && hot=$((hot + 1)) || hot=0
  maj0=$maj
  why=""
  [ "$avail" -lt 30000 ] && why="MemAvailable ${avail}kB"
  [ $(( swap0 - swap )) -gt 250000 ] && why="swap grew $(( (swap0 - swap) / 1024 ))MB"
  [ $hot -ge 10 ] && why="thrashing (swap-in)"
  [ "$(date +%s)" -ge "$end" ] && why="time limit"
  if [ -n "$why" ]; then
    echo "watchdog: kill ($why)" | tee -a /tmp/zb.out
    pkill -9 -f "chromium-headless-[s]hell"; kill -9 $PID
    break
  fi
  sleep 0.5
done
