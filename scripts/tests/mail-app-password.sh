#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Mail and app passwords, in the forge VM (x86-64): a fake Gmail and Yahoo that answer
# logging in word for word as the real ones do (scripts/tests/mail-fake-provider.py), a
# test authority for their certificates (trusted only through SSL_CERT_FILE), and Mail's
# tests against them. Everything is under /tmp/g4fake, on 127.0.0.1, high ports.
#   scripts/tests/mail-app-password.sh certs    the test authority and localhost's certificate
#   scripts/tests/mail-app-password.sh start | stop | log
#   scripts/tests/mail-app-password.sh test     build mail-test, then: mail-test mime, mail-test apppw
#   scripts/tests/mail-app-password.sh ui-home  a scratch home for mail-app.sh with a Gmail account at
#                                               the fake, its normal password kept (so Mail asks again)
# Run in the VM: bin/forge run scripts/tests/mail-app-password.sh test
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
D=/tmp/g4fake
mkdir -p $D

certs() {
	[ -f $D/server.pem ] && return
	(cd $D && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout ca.key -out ca.pem -days 30 \
		-subj "/CN=G4 Linux Mail test authority" > /dev/null 2>&1 &&
	openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout server.key -out server.csr \
		-subj "/CN=localhost" > /dev/null 2>&1 &&
	printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth\n' > ext.cnf &&
	openssl x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out server.pem -days 30 \
		-extfile ext.cnf > /dev/null 2>&1) || { echo "certs failed"; exit 1; }
	echo "test authority: $D/ca.pem"
}

start() {
	certs
	stop > /dev/null
	: > $D/fake.log
	setsid python3 $REPO/scripts/tests/mail-fake-provider.py $D > $D/server.out 2>&1 < /dev/null &
	echo $! > $D/server.pid
	for _ in $(seq 1 30); do grep -q listening $D/server.out 2>/dev/null && break; sleep .2; done
	cat $D/server.out
}

stop() {
	[ -f $D/server.pid ] && kill "$(cat $D/server.pid)" 2>/dev/null
	rm -f $D/server.pid
	echo stopped
}

case "${1:-}" in
certs) certs ;;
start) start ;;
stop) stop ;;
log) cat $D/fake.log ;;
test)
	start
	rm -rf $D/build $D/home && mkdir -p $D/build $D/home $D/run && chmod 700 $D/run
	cp -a $REPO/apps/mail/. $D/build/ && cd $D/build || exit 1
	make -s -j8 CFLAGS="-O1 -g" mail-test > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -20
	export HOME=$D/home XDG_CONFIG_HOME=$D/home/.config XDG_DATA_HOME=$D/home/.local/share XDG_CACHE_HOME=$D/home/.cache
	export XDG_RUNTIME_DIR=$D/run SSL_CERT_FILE=$D/ca.pem
	echo "== mail-test mime"; ./mail-test mime | tail -3
	echo "== mail-test apppw"; ./mail-test apppw localhost
	r=$?
	grep -c "" $D/fake.log | sed 's/^/fake server log lines: /'
	! grep -E "kauri|rimu|totara|pohutukawa|wxyz|qrstuv" $D/fake.log && echo "no password in the fake's log"
	exit $r ;;
ui-home)
	# for scripts/tests/mail-app.sh (G4MT_CA=$D/ca.pem): a Gmail account at the fake
	T=/tmp/g4mt/home
	mkdir -p $T/.config/g4linux/mail $T/.local/share/g4linux/mail
	chmod 700 $T/.config/g4linux/mail $T/.local/share/g4linux/mail
	cat > $T/.config/g4linux/mail/accounts.conf <<EOF
[Account a1]
Description=Google
Name=Aroha Test
Email=aroha.test@gmail.com
IncomingServer=localhost
IncomingPort=12993
IncomingSecurity=tls
IncomingUser=aroha.test@gmail.com
OutgoingServer=localhost
OutgoingPort=12465
OutgoingSecurity=tls
OutgoingUser=aroha.test@gmail.com
Signature=
Provider=gmail
ServerSavesSent=true
Enabled=true
EOF
	# the normal password, as someone would first type it (base64: the file's format)
	printf 'a1\t%s\n' "$(printf '%s' 'kauri-normal-pass' | base64)" > $T/.local/share/g4linux/mail/passwords
	chmod 600 $T/.config/g4linux/mail/accounts.conf $T/.local/share/g4linux/mail/passwords
	echo "a Gmail account at the fake in $T" ;;
*) sed -n '3,13p' "$0" ;;
esac
