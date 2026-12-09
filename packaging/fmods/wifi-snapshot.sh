#!/bin/sh
set -eu

token=${1:-}
case "$token" in
    ''|*[!0-9]*) exit 2 ;;
esac
[ "${#token}" -le 16 ] || exit 2

PATH=/proc/boot:/sbin:/usr/sbin:/bin:/usr/bin:$PATH
export LC_ALL=C
result=/fs/tmpfs/syncplay-wifi.txt
stage="$result.$token"
trap 'rm -f "$stage"' 0

if interfaces=$(ifconfig -a 2>/dev/null); then
    {
        printf '%s\n' "$token"
        printf '%s\n' "$interfaces" | awk '
            /^[^[:space:]]/ {
                name = tolower($1)
                sub(/:$/, "", name)
                wifi = (name ~ /^(wl(an)?|mlan|ath|wifi|tiw|sta)[_[:alnum:]-]*$/)
            }
            wifi && $1 == "inet" {
                n = split($2, ip, ".")
                if (n != 4) next
                for (i = 1; i <= 4; i++) {
                    if (ip[i] !~ /^[0-9]+$/ || length(ip[i]) > 3 || ip[i] > 255) next
                }
                if (ip[1] == 10 || (ip[1] == 172 && ip[2] >= 16 && ip[2] <= 31) ||
                    (ip[1] == 192 && ip[2] == 168)) {
                    if (!seen[$2]++) print $2
                }
            }
        '
    } > "$stage"
else
    printf '%s\n%s\n' "$token" 'unavailable' > "$stage"
fi
mv -f "$stage" "$result"
