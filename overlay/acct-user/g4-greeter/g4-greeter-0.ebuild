# The account G4 Linux's login window (g4-login) runs as, under g4-dm: never root,
# no home (g4-dm gives it a fresh folder in /run/g4-dm each time), no shell, no
# password, and no groups but its own (it needs nothing but its X connection).
EAPI=8
inherit acct-user

DESCRIPTION="The account G4 Linux's login window runs as (g4linux/dm)"
KEYWORDS="ppc"

# An overlay's: a free ID is picked when it's made.
ACCT_USER_ID=-1
ACCT_USER_GROUPS=( g4-greeter )
ACCT_USER_HOME=/dev/null
ACCT_USER_SHELL=/sbin/nologin

acct-user_add_deps
