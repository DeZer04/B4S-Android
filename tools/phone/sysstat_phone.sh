#!/system/bin/sh
# B4S, 2026-12-06 (docs/research/battle-stutter.md): system-wide samples on the phone, for the battle
# phases where other work took the big cores. Pushed and started by the battle bench with SYSSTAT=1
# (build/phone-tools-tmp/battle_bench.sh, tools/phone/app_bench.sh); its output goes to
# build/phone-logs/<label>/sysstat.txt and tools/phone/sysstat_summary.py reads it with the game.log.
#   usage: sh sysstat_phone.sh <seconds> <game.log path> [step seconds=2]
# Each sample: "T <uptime s> <game.log size in bytes> <wall clock>", the cpu lines of /proc/stat, a few
# /proc/meminfo and /proc/vmstat lines, /proc/pressure/{memory,cpu,io}, then between "P" and "E" every
# process's /proc/<pid>/stat line (parsed on the PC: toybox has no awk).
secs=${1:-120}
log=${2:-/sdcard/B4S/logs/game.log}
step=${3:-2}
now() { cut -d. -f1 /proc/uptime; }
end=$(( $(now) + secs ))
while [ "$(now)" -lt "$end" ]; do
  echo "T $(cut -d' ' -f1 /proc/uptime) $(stat -c %s "$log" 2>/dev/null || echo -1) $(date +%H:%M:%S)"
  grep '^cpu' /proc/stat
  grep -E '^(MemTotal|MemFree|MemAvailable|Cached|SwapTotal|SwapFree|Active\(anon\)|Inactive\(anon\)|Active\(file\)|Inactive\(file\)|Shmem|Mlocked):' /proc/meminfo
  grep -E '^(pgscan_kswapd|pgscan_direct|pgsteal_kswapd|pgsteal_direct|pswpin|pswpout|pgmajfault|workingset_refault_anon|workingset_refault_file|workingset_refault|allocstall_normal|allocstall_movable|compact_stall|oom_kill) ' /proc/vmstat
  for r in memory cpu io; do echo "PSI $r $(tr '\n' ' ' < /proc/pressure/$r 2>/dev/null)"; done
  echo P
  cat /proc/[0-9]*/stat 2>/dev/null
  echo E
  sleep "$step"
done
