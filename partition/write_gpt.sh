#!/system/bin/sh
# Runs in the recovery, started by partition.ps1. Usage: write_gpt.sh check|write|look|settle|restore    (files from make_gpt.py in /tmp/gpt_new)
#   look     which table is on the disk: new, old, mixed (a writing that was broken off between two pieces) or other. Changes nothing
#   settle   mixed: puts the old table back
trap "" HUP PIPE      # the cable may come loose: what has begun is finished all the same
D=/dev/block/sda; W=/tmp/gpt_new
[ "$(getprop ro.product.device)" = peridot ] && [ "$(id -u)" = 0 ] || { echo "STOP: wrong phone or no root"; exit 1; }
[ "$(blockdev --getsize64 $D)" = "$(cat $W/disk.txt)" ] && [ "$(blockdev --getss $D)" = 4096 ] || { echo "STOP: another disk"; exit 1; }
[ "$(wc -l < $W/plan.txt)" -ge 4 ] || { echo "STOP: plan missing"; exit 1; }
sha() { dd if=$D bs=4096 skip=$1 count=1 2>/dev/null | sha256sum | cut -d' ' -f1; }
fsha() { sha256sum $1 | cut -d' ' -f1; }
same() { # $1 = old|new : does the disk hold that version everywhere?
  r=0; while read n lba o w; do [ -n "$n" ] || continue; x=$o; [ $1 = new ] && x=$w; [ "$(sha $lba)" = "$x" ] || { echo "  $n differs from $1"; r=1; }; done < $W/plan.txt; return $r; }
state() {
  same new > /dev/null && { echo new; return; }; same old > /dev/null && { echo old; return; }
  while read n lba o w; do [ -n "$n" ] || continue; x=$(sha $lba); [ "$x" = "$o" ] || [ "$x" = "$w" ] || { echo other; return; }; done < $W/plan.txt; echo mixed; }
put() { # $1 = suffix
  while read n lba o w; do [ -n "$n" ] || continue; dd if=$W/$n$1 of=$D bs=4096 seek=$lba count=1 conv=notrunc,fsync 2>/dev/null || echo "  write error $n"; done < $W/plan.txt; sync; echo 3 > /proc/sys/vm/drop_caches; }

while read n lba o w; do [ -n "$n" ] || continue
  [ "$(fsha $W/$n.old.bin)" = "$o" ] && [ "$(fsha $W/$n.bin)" = "$w" ] || { echo "STOP: file $n damaged"; exit 1; }
done < $W/plan.txt

read elba ecount esum < $W/esp.txt; [ -n "$esum" ] && [ "$(fsha $W/esp.bin)" = "$esum" ] || { echo "STOP: file esp damaged"; exit 1; }

case "$1" in
  look) echo "TABLE: $(state)"; exit 0;;
  settle) [ "$(state)" = mixed ] || { echo "STOP: nothing to put right"; exit 1; }; put .old.bin; same old && echo "RESTORED: old table is on the disk"; exit $?;;
  restore) same new || { echo "STOP: the disk does not hold the new table"; exit 1; }; put .old.bin; same old && echo "RESTORED: old table is on the disk"; exit $?;;
  check|write) same old || { echo "STOP: the phone's table is not the one of the backup"; exit 1; }; echo "OK: live table = backup";;
  *) exit 2;;
esac
[ "$1" = write ] || exit 0

for m in /sdcard /data/media /data/user/0 /data; do umount $m 2>/dev/null; done
mount | grep -q ' /data ' && { echo "STOP: /data is still in use"; exit 1; }
# First the empty start partition (its place holds nothing that is needed). If this fails, the old table is still there and everything can be repeated
dd if=$W/esp.bin of=$D bs=4096 seek=$elba count=$ecount conv=notrunc,fsync 2>/dev/null; sync; echo 3 > /proc/sys/vm/drop_caches
[ "$(dd if=$D bs=4096 skip=$elba count=$ecount 2>/dev/null | sha256sum | cut -d' ' -f1)" = "$esum" ] || { echo "PROBLEM: the start partition reads back wrong, the table was not changed"; exit 1; }
echo "OK: start partition formatted"
put .bin
data=$(cat $W/data.txt)
if same new; then
  # Android stays: its old file system is larger than the partition now, so nobody may use it any more
  [ "$data" -gt 0 ] && { dd if=/dev/zero of=$D bs=4096 seek=$data count=1024 conv=notrunc,fsync 2>/dev/null; sync; }
  echo "WRITTEN: new table is on the disk"; else echo "PROBLEM: putting the old table back"; put .old.bin; same old && echo "old table restored"; exit 1; fi
