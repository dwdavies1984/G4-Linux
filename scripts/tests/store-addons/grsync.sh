# Grsync's core job: a saved session that mirrors a folder (rsync underneath), run as
# `grsync -e` runs it (its progress window, then done), and the copy compared.
rm -rf ~/SyncMe /tmp/grsync-dst; mkdir -p ~/.config/grsync ~/SyncMe/photos
for i in 1 2 3; do head -c 200000 /dev/urandom > ~/SyncMe/photos/p$i.dat; done
echo hello > ~/SyncMe/note.txt
cat > ~/.config/grsync/grsync.ini <<'INI'
[__CONFIG]
command=rsync
last_session=default

[default]
text_source=/home/live/SyncMe/
text_dest=/tmp/grsync-dst
check_time=true
check_verbose=true
check_progr=true
is_set=false
INI
mkdir -p /tmp/grsync-dst
t0=$(date +%s); grsync -e default > /tmp/grsync-e.log 2>&1 &
G=$!
for i in $(seq 1 120); do [ -f /tmp/grsync-dst/photos/p3.dat ] && [ -f /tmp/grsync-dst/note.txt ] && break; sleep 2; done
echo "synced after $(( $(date +%s) - t0 )) s"
find /tmp/grsync-dst -type f | sort
cmp ~/SyncMe/photos/p2.dat /tmp/grsync-dst/photos/p2.dat && echo "IDENTICAL"
sleep 5; kill $G 2>/dev/null; true
