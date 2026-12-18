#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-dm's X start wait: a stand-in X server busy for 75 s (waited for: "still working",
# then ready) and one asleep for 75 s (restarted at 60 s). As root in the forge VM, after
# vm.sh build:  sudo bash apps/dm/tests/slow-x.sh   (stops only what it starts)
set -u
W=/var/tmp/slowx; rm -rf $W; mkdir -p $W
cat > $W/busyx <<'X'
#!/bin/bash
end=$((SECONDS+75)); while [ $SECONDS -lt $end ]; do :; done
exec /usr/bin/Xvfb "$@"
X
cat > $W/sleepx <<'X'
#!/bin/bash
sleep 75
exec /usr/bin/Xvfb "$@"
X
chmod 755 $W/busyx $W/sleepx
for kind in busyx sleepx; do
  printf 'display=:149\nvt=0\nx-server=%s\nx-options=-screen 0 800x600x24\ngreeter=/bin/false\nsession=/bin/false\nlog=%s\n' "$W/$kind" "$W/$kind.log" > $W/$kind.conf
  chmod 644 $W/$kind.conf
  setsid /tmp/g4dm/bin/g4-dm -n -c $W/$kind.conf < /dev/null > $W/$kind.out 2>&1 &
  pid=$!
  sleep 100
  echo "== $kind"; grep -E 'X server' $W/$kind.log | sed 's/^[^]]*] //' | head -5; grep -iE 'fatal|error|cannot|already' $W/$kind.out | head -3
  kill -TERM -$pid 2>/dev/null; sleep 3; kill -KILL -$pid 2>/dev/null
done
rm -rf $W /tmp/.X149-lock /tmp/.X11-unix/X149
