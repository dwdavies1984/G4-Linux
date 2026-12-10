#!/usr/bin/env bash
# check-config.sh FINAL_CONFIG FRAGMENT...
#
# Kconfig silently drops settings it cannot honour (a renamed symbol, an unmet
# dependency). On this machine a dropped line means a missing driver, so every
# setting in our fragments must appear verbatim in the final .config.
set -euo pipefail
final="$1"; shift
bad=0
while IFS= read -r want; do
  case "$want" in
    CONFIG_*=*)                 sym="${want%%=*}" ;;
    "# CONFIG_"*" is not set")  sym="${want#\# }"; sym="${sym%% *}" ;;
    *) continue ;;
  esac
  have="$(grep -E "^(# )?$sym[= ]" "$final" || true)"
  [ "$have" = "$want" ] && continue
  # "not set" is also satisfied when the option vanished with its dependencies.
  [ -z "$have" ] && [ "$want" = "# $sym is not set" ] && continue
  printf '  %-42s wanted %-24s got %s\n' "$sym" "$(printf '%s' "$want" | sed -E 's/^CONFIG_[^=]*=//; s/^# .*/(not set)/')" "${have:-(absent)}"
  bad=$((bad + 1))
done < <(cat "$@")
if [ "$bad" -gt 0 ]; then
  echo "check-config: $bad requested setting(s) did not apply"
  exit 1
fi
echo "check-config: every requested setting applied"
