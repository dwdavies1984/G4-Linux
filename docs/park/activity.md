# Activity Monitor (apps/activity, g4-activity): done 2026-12-17 (not committed since 2aee717)

## Done and verified
- Builds with 0 warnings: forge VM (x86-64, -O1 and -O2) and the PowerPC build root
  (-O2 -mcpu=7450 -maltivec). Scripts: overlay/.shchk/utils/activity/{sync.sh,build.sh}.
- Ebuild: overlay/g4linux/activity/{activity-1.ebuild,metadata.xml,Manifest}; pack line in
  forge/overlay.sh. `ebuild activity-1.ebuild clean install` (no merge) installs
  /usr/bin/g4-activity, /usr/libexec/g4linux/g4-activity-signal (0755),
  /usr/share/applications/g4-activity.desktop, /usr/share/polkit-1/actions/org.g4linux.activity.policy.
- All five views with test power/battery data; sorting (58/58 header clicks in order, numbers
  biggest first); search; My/All/Other Users' Processes; Quit (SIGTERM); Force Quit after the
  "hasn't quit" question; Send Signal (STOP then CONT); another user's process through pkexec
  (stand-in that runs sudo): the helper quit root's process; password refused (127): alert;
  cancelled (126): silent; Inspect (all four tabs, parent link, Not permitted for root's).
- Helper checks: 20/20 in the VM, 19/19 as root in the PowerPC build root (qemu-user).
- Cost: see the report. G4_ACTIVITY_DEBUG=1 prints each sample's reading and drawing cost.
- Screenshots: out/utils/activity-*.png (16).

## Integration still needed (not applied)
See the report to the coordinator (menu.conf, store.conf, desktop-4.ebuild, /Applications
launcher, polkit agent, menu bar popover).
