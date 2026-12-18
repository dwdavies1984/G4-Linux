# G4 Linux: the graphical desktop.
# desktop-7: printing, as the Mac does it: CUPS 2.4 with driverless printing (IPP Everywhere,
# AirPrint, Mopria: most printers of the last ten years, on the network or found by Avahi),
# and cups-filters drawing with MuPDF, already here for PDFs, in place of Ghostscript and
# Poppler (our copies: overlay/net-print); QPDF arranges the pages (pdftopdf). The print
# dialog is GTK's own (gtk+[cups]); System Settings has Printers & Scanners. Older printers'
# drivers (Gutenprint, foo2zjs, HPLIP) are App Store add-ons. 13.5 MB installed, 2.6 MB of the
# disc (forge/image.sh leaves out CUPS's test documents, manual and tools for driver makers).
# desktop-6 (later): Help Improve G4 Linux (g4linux/help) is on the disc, installed with
# every Mac rather than from the App Store (Dylan, 18 December 2026).
# desktop-6: WebP pictures in Pictures, Photos and Files' previews (gdk-pixbuf's WebP
# loader, 67 KB; libwebp is already there for WebKit).
# desktop-5: no picom: g4-compositor is G4 Linux's one compositor.
EAPI=8

DESCRIPTION="G4 Linux's Mac-style desktop: X.Org, its window manager, menu bar and Dock, and login screen"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

# desktop-4 (G4 Linux 27): System Settings (g4linux/settings), G4 Linux's own settings app;
# Mac-style icons built in (g4linux/icons, WhiteSur), and the Mac
# Look add-on taken away (its blocker); G4 Linux's own window manager (g4linux/wm) in place of Window Maker,
# login screen (g4linux/dm) in place of WDM (with it goes Window Maker's WINGs library, its
# last user), lock screen (g4linux/lock) in place of xscreensaver, and password prompts
# (g4linux/polkit-agent) in place of polkit-gnome; notifications are in the shell, not dunst.
# desktop-3: x11-apps/mesa-progs (glxinfo, glxgears), to see what the graphics chip runs;
# Files, Terminal, Text and Pictures, G4 Linux's own, in place of XFCE's Thunar (with
# its volume manager and Tumbler), xfce4-terminal, Mousepad and Ristretto: no XFCE.
# desktop-2: media-libs/mesa-amber, 3D for the chips today's Mesa dropped (Radeon
# 7500/9000/9200, GeForce4 Go); g4-graphics points X at it on those Macs.
RDEPEND="
	g4linux/system
	x11-base/xorg-server
	x11-apps/xinit
	x11-drivers/xf86-video-nouveau
	x11-drivers/xf86-video-ati
	x11-drivers/xf86-video-r128
	x11-drivers/xf86-video-fbdev
	sys-firmware/radeon-microcode
	sys-firmware/usb-wifi-firmware
	x11-drivers/xf86-input-libinput
	x11-apps/setxkbmap
	x11-apps/xrandr
	x11-apps/xset
	x11-apps/xsetroot
	x11-apps/xprop
	x11-apps/xdpyinfo
	x11-apps/xmodmap
	x11-apps/xrdb
	media-libs/mesa
	media-libs/mesa-amber
	x11-apps/mesa-progs
	g4linux/wm
	g4linux/dm
	g4linux/settings
	g4linux/calculator
	g4linux/icons
	!g4linux/mac-look
	g4linux/shell
	g4linux/files
	g4linux/terminal
	g4linux/diskutil
	g4linux/activity
	g4linux/polkit-agent
	x11-themes/apple-cursor
	media-fonts/inter
	media-fonts/jetbrains-mono
	x11-terms/xterm
	gnome-base/gvfs
	sys-fs/udisks
	x11-misc/xdg-utils
	x11-misc/xdg-user-dirs
	g4linux/lock
	g4linux/keychain
	g4linux/setup
	g4linux/help
	g4linux/savers
	x11-misc/xclip
	media-gfx/scrot
	media-fonts/dejavu
	media-fonts/liberation-fonts
	media-fonts/terminus-font
	media-fonts/noto-emoji
	media-fonts/droid
	media-fonts/lohit-devanagari
	x11-themes/adwaita-icon-theme
	x11-themes/hicolor-icon-theme
	g4linux/text
	g4linux/notes
	g4linux/reminders
	g4linux/stickies
	g4linux/voicememos
	g4linux/mail
	g4linux/calendar
	g4linux/contacts
	g4linux/today
	g4linux/photos
	g4linux/videos
	g4linux/books
	g4linux/dictionary
	g4linux/fontbook
	g4linux/console
	g4linux/pictures
	gui-libs/gdk-pixbuf-loader-webp
	g4linux/archive
	net-print/cups
	net-print/cups-filters
"
