#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Mail's sign-in, in the forge VM (x86-64): a fake Gmail, Yahoo and Outlook that answer
# logging in word for word as the real ones do, and a fake Google and Microsoft sign-in
# (scripts/tests/mail-fake-provider.py); a stand-in browser (mail-fake-browser.py) as the
# default for https in the test's own home; a test authority for the certificates
# (trusted only through SSL_CERT_FILE); a test oauth.conf with made-up client IDs; and
# Mail's tests against them. Everything is under /tmp/g4fake, on 127.0.0.1, high ports;
# nothing reaches a real provider.
#   scripts/tests/mail-app-password.sh certs    the test authority and localhost's certificate
#   scripts/tests/mail-app-password.sh start | stop | log | browser-log
#   scripts/tests/mail-app-password.sh test     build mail-test, then: mail-test mime, apppw, oauth, oauth-off
#   scripts/tests/mail-app-password.sh ui-home  a scratch home for mail-app.sh with a Gmail account at
#                                               the fake, its normal password kept (so Mail asks again)
#   scripts/tests/mail-app-password.sh ui-browser HOME   the stand-in browser as HOME's default for https
#   scripts/tests/mail-app-password.sh admin WHAT        the fake's /admin/WHAT (mode?m=hang, revoke?user=...)
# Run in the VM: bin/forge run scripts/tests/mail-app-password.sh test
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
D=/tmp/g4fake
mkdir -p $D

certs() {
	# (strict enough for Python 3.13's checks too: key usages, key identifiers)
	[ -f $D/server.pem ] && [ -f $D/certs-2 ] && return
	rm -f $D/server.pem $D/ca.pem
	(cd $D && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout ca.key -out ca.pem -days 30 \
		-subj "/CN=G4 Linux Mail test authority" -addext "basicConstraints=critical,CA:TRUE" \
		-addext "keyUsage=critical,keyCertSign,cRLSign" -addext "subjectKeyIdentifier=hash" > /dev/null 2>&1 &&
	openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout server.key -out server.csr \
		-subj "/CN=localhost" > /dev/null 2>&1 &&
	printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth\nkeyUsage=critical,digitalSignature\nbasicConstraints=CA:FALSE\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n' > ext.cnf &&
	touch certs-2 &&
	openssl x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out server.pem -days 30 \
		-extfile ext.cnf > /dev/null 2>&1) || { echo "certs failed"; exit 1; }
	echo "test authority: $D/ca.pem"
}

# made-up client IDs, and the fake's endpoints (never anything real)
oauth_conf() {
	cat > $D/oauth.conf <<EOF
[google]
ClientID=g4-test-client.apps.googleusercontent.com
ClientSecret=g4-test-secret
AuthorizeURL=https://localhost:12443/google/authorize
TokenURL=https://localhost:12443/google/token
[microsoft]
ClientID=00000000-0000-4000-8000-00000000a4a4
AuthorizeURL=https://localhost:12443/microsoft/authorize
TokenURL=https://localhost:12443/microsoft/token
EOF
}

# the stand-in browser as the default for http(s) in home $1
browser() {
	mkdir -p $1/.local/share/applications $1/.config
	printf '#!/bin/sh\nexport G4FAKE_DIR=%s SSL_CERT_FILE=%s/ca.pem\nexec python3 %s/scripts/tests/mail-fake-browser.py "$1"\n' \
		$D $D $REPO > $D/browser.sh
	chmod +x $D/browser.sh
	printf '[Desktop Entry]\nType=Application\nName=Stand-in Browser\nExec=%s/browser.sh %%u\nMimeType=x-scheme-handler/http;x-scheme-handler/https;\nNoDisplay=true\n' \
		$D > $1/.local/share/applications/g4-test-browser.desktop
	printf '[Default Applications]\nx-scheme-handler/https=g4-test-browser.desktop\nx-scheme-handler/http=g4-test-browser.desktop\n' \
		> $1/.config/mimeapps.list
}

start() {
	certs
	oauth_conf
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
browser-log) cat $D/browser.log ;;
ui-browser) browser "$2"; echo "the stand-in browser is $2's default for https" ;;
admin) curl -s --cacert $D/ca.pem "https://localhost:12443/admin/$2"; echo ;;
test)
	start
	rm -rf $D/build $D/home && mkdir -p $D/build $D/home $D/run && chmod 700 $D/run
	cp -a $REPO/apps/mail/. $D/build/ && cd $D/build || exit 1
	make -s -j8 CFLAGS="-O1 -g" mail-test > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -20
	export HOME=$D/home XDG_CONFIG_HOME=$D/home/.config XDG_DATA_HOME=$D/home/.local/share XDG_CACHE_HOME=$D/home/.cache
	export XDG_RUNTIME_DIR=$D/run SSL_CERT_FILE=$D/ca.pem G4_MAIL_DEBUG=1
	browser $D/home
	: > $D/browser.log
	echo "== mail-test mime"; ./mail-test mime 2> /dev/null | tail -1
	echo "== mail-test apppw"; ./mail-test apppw localhost 2> $D/debug-apppw.log
	r1=$?
	echo "== mail-test oauth"; G4_MAIL_OAUTH_CONF=$D/oauth.conf ./mail-test oauth localhost 2> $D/debug-oauth.log
	r2=$?
	echo "== mail-test oauth-off"; G4_MAIL_OAUTH_CONF=/dev/null ./mail-test oauth-off 2> /dev/null
	r3=$?
	echo "== the stand-in browser"; cat $D/browser.log
	grep -c "" $D/fake.log | sed 's/^/fake server log lines: /'
	! grep -E "kauri|rimu|totara|pohutukawa|wxyz|qrstuv" $D/fake.log && echo "no password in the fake's log"
	# Mail's own log (G4_MAIL_DEBUG=1): never a token, code or verifier
	! grep -E "ya29\.fake|1//0fake|M\.C5fake|EwBfake|4/0fake|code_verifier|Bearer " $D/debug-*.log && echo "no token in Mail's debug log"
	grep -c "" $D/debug-oauth.log | sed 's/^/Mail debug log lines (oauth): /'
	[ $r1 = 0 ] && [ $r2 = 0 ] && [ $r3 = 0 ] ;;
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
