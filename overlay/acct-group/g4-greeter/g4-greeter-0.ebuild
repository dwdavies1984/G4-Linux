# The group of G4 Linux's login window (g4-dm runs g4-login as acct-user/g4-greeter).
EAPI=8
inherit acct-group

DESCRIPTION="The group of G4 Linux's login window (g4linux/dm)"
KEYWORDS="ppc"

# An overlay's: a free ID is picked when it's made.
ACCT_GROUP_ID=-1
