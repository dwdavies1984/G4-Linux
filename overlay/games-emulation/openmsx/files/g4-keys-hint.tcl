# G4 Linux: on a player's first start, a word on the Mac's keys (once; a marker in their
# openMSX folder says it has been shown).
namespace eval g4_keys_hint {
	set marker [file join $::env(OPENMSX_USER_DATA) g4-keys-hint-shown]
	if {![file exists $marker]} {
		after realtime 2 {
			message "Command-O opens openMSX's menu. Command-Q, or Exit in the menu, quits." info
		}
		catch {
			file mkdir [file dirname $marker]
			close [open $marker w]
		}
	}
}
