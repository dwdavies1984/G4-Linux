#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A mail server for testing Mail (apps/mail) in the forge VM, all of it under
# /tmp/g4mail/srv and on high ports, so it disturbs nothing else in the VM:
#   Dovecot 2.4  IMAPS 10993, IMAP+STARTTLS 10143 (a private instance, not the system's)
#   submission   SMTPS 10465, SMTP+STARTTLS 10587 (Python aiosmtpd; delivers to Dovecot by LMTP)
#   bad TLS      11993: IMAPS with a self-signed certificate (for the warning sheet)
#   ISPDB        https://localhost:10443/v1.1/DOMAIN (a stand-in for Mozilla's, for autoconfig)
# Certificates come from a test authority (ca.pem): tests trust it with SSL_CERT_FILE,
# explicitly; nothing is added to the system's trust.
# Accounts (fictional people): aroha@g4test.nz (a small mailbox for screenshots) and
# kiri@g4test.nz (20,000 messages, for speed). The passwords are in users.
#   scripts/tests/mail-server.sh setup     certificates, config, accounts, mailboxes
#   scripts/tests/mail-server.sh start | stop | status | log
# Run in the VM: bin/forge run scripts/tests/mail-server.sh setup
# (needs apt: dovecot-imapd dovecot-lmtpd python3-aiosmtpd socat)
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=/tmp/g4mail/srv
U=$(id -u) G=$(id -g)
PW_AROHA='pōhutukawa-2026'
PW_KIRI='kiri-test-pass'

conf() {
	cat > $S/dovecot.conf <<EOF
dovecot_config_version = 2.4.1
dovecot_storage_version = 2.4.1
instance_name = g4mailtest
base_dir = $S/run
state_dir = $S/state
listen = 127.0.0.1
protocols = imap lmtp
log_path = $S/dovecot.log
default_login_user = dovenull
default_internal_user = dovecot
default_internal_group = dovecot

mail_driver = maildir
mail_path = ~/Maildir
mail_home = $S/mail/%{user | username}

passdb passwd-file {
  passwd_file_path = $S/users
}
userdb passwd-file {
  passwd_file_path = $S/users
}

ssl = required
ssl_server_cert_file = $S/server.pem
ssl_server_key_file = $S/server.key

service imap-login {
  inet_listener imap {
    port = 10143
  }
  inet_listener imaps {
    port = 10993
    ssl = yes
  }
}
service lmtp {
  unix_listener lmtp {
    mode = 0666
  }
}

namespace inbox {
  inbox = yes
  separator = /
  mailbox Drafts {
    special_use = \\Drafts
    auto = subscribe
  }
  mailbox Sent {
    special_use = \\Sent
    auto = subscribe
  }
  mailbox Junk {
    special_use = \\Junk
    auto = subscribe
  }
  mailbox Trash {
    special_use = \\Trash
    auto = subscribe
  }
  mailbox Archive {
    special_use = \\Archive
    auto = subscribe
  }
}
EOF
}

case "${1:-}" in
setup)
	sudo rm -rf $S
	mkdir -p $S/run $S/state $S/mail $S/received $S/ispdb/v1.1
	cd $S
	# the test authority, and a certificate from it for localhost
	openssl req -x509 -newkey rsa:2048 -nodes -days 30 -subj "/CN=G4 Mail Test Authority" \
		-keyout ca.key -out ca.pem 2>/dev/null
	openssl req -newkey rsa:2048 -nodes -subj "/CN=localhost" -keyout server.key -out server.csr 2>/dev/null
	printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth\n' > ext.cnf
	openssl x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -days 30 -extfile ext.cnf -out server.pem 2>/dev/null
	# and one signed by itself, which Mail must refuse
	openssl req -x509 -newkey rsa:2048 -nodes -days 30 -subj "/CN=localhost/O=Not To Be Trusted" \
		-addext "subjectAltName=DNS:localhost" -keyout bad.key -out bad.pem 2>/dev/null
	chmod 644 server.key bad.key
	printf 'aroha@g4test.nz:{PLAIN}%s:%s:%s::%s/mail/aroha::\nkiri@g4test.nz:{PLAIN}%s:%s:%s::%s/mail/kiri::\n' \
		"$PW_AROHA" $U $G $S "$PW_KIRI" $U $G $S > users
	chmod 644 users
	conf
	# Mozilla-style autoconfig for g4test.nz
	cat > $S/ispdb/v1.1/g4test.nz <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<clientConfig version="1.1">
  <emailProvider id="g4test.nz">
    <domain>g4test.nz</domain>
    <displayName>G4 Test Mail</displayName>
    <incomingServer type="imap">
      <hostname>localhost</hostname><port>10143</port><socketType>plain</socketType>
      <username>%EMAILADDRESS%</username><authentication>password-cleartext</authentication>
    </incomingServer>
    <incomingServer type="imap">
      <hostname>localhost</hostname><port>10993</port><socketType>SSL</socketType>
      <username>%EMAILADDRESS%</username><authentication>password-cleartext</authentication>
    </incomingServer>
    <outgoingServer type="smtp">
      <hostname>localhost</hostname><port>10587</port><socketType>STARTTLS</socketType>
      <username>%EMAILADDRESS%</username><authentication>password-cleartext</authentication>
    </outgoingServer>
  </emailProvider>
</clientConfig>
EOF
	python3 $REPO/scripts/tests/mail-gen.py $S/mail
	echo "set up in $S" ;;
start)
	"$0" stop >/dev/null 2>&1
	touch $S/dovecot.log 2>/dev/null; sudo chmod 644 $S/dovecot.log
	sudo dovecot -c $S/dovecot.conf || { tail -20 $S/dovecot.log; exit 1; }
	setsid python3 $REPO/scripts/tests/mail-submit.py $S > $S/submit.log 2>&1 < /dev/null &
	setsid socat openssl-listen:11993,bind=127.0.0.1,reuseaddr,fork,cert=$S/bad.pem,key=$S/bad.key,verify=0 tcp:127.0.0.1:10143 \
		> $S/socat.log 2>&1 < /dev/null &
	(cd $S/ispdb && exec setsid python3 -c "
import http.server, ssl
s = http.server.HTTPServer(('127.0.0.1', 10443), http.server.SimpleHTTPRequestHandler)
c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain('$S/server.pem', '$S/server.key')
s.socket = c.wrap_socket(s.socket, server_side=True); s.serve_forever()" > $S/ispdb.log 2>&1 < /dev/null &)
	sleep 1.5
	"$0" status ;;
stop)
	sudo doveadm -c $S/dovecot.conf stop 2>/dev/null
	pkill -f "mail-submit.py $S"; pkill -f "openssl-listen:11993"; pkill -f "127.0.0.1', 10443"
	echo stopped ;;
status)
	ss -ltn | grep -E ':(10143|10993|10465|10587|11993|10443) ' | awk '{print $4}' | sort ;;
log)
	tail -30 $S/dovecot.log; tail -10 $S/submit.log ;;
*)
	sed -n '3,18p' "$0" ;;
esac
