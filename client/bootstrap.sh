#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# All variable data arrives on stdin; this script is constant SSH command text.
set -eu
saved_locale=${LC_ALL-}; locale_set=${LC_ALL+x}
LC_ALL=C; export LC_ALL
fail() { printf '%s\n' "$*" >&2; exit 6; }
printf 'SWRBOOT/1 %s %s\n' "$(uname -s)" "$(uname -m)"
IFS=' ' read -r magic digest size || exit 1
[ "$magic" = SWRPAYLOAD/1 ] || fail 'invalid payload envelope'
[ "${#digest}" = 64 ] || fail 'invalid digest'
case "$digest" in *[!0-9a-f]*) fail 'invalid digest';; esac
case "$size" in ''|*[!0-9]*) fail 'invalid size';; esac
if [ "$size" -lt 64 ] || [ "$size" -gt 134217728 ]; then fail 'invalid size'; fi
umask 077
uid=$(id -u)
for path in "$HOME/.local" "$HOME/.local/lib" "$HOME/.local/lib/ssh-wayremote"; do
    [ ! -L "$path" ] || fail 'unsafe installation symlink'
    if [ ! -e "$path" ]; then mkdir "$path" 2>/dev/null || [ -d "$path" ] || exit 1; fi
    if [ ! -d "$path" ] || [ "$(stat -c %u "$path")" != "$uid" ]; then fail 'unsafe installation owner'; fi
    case "$(stat -c %a "$path")" in 700|750|755) ;; *) fail 'unsafe installation permissions';; esac
done
dir=$HOME/.local/lib/ssh-wayremote
[ "$(stat -c %a "$dir")" = 700 ] || fail 'installation directory must be private'
[ ! -L "$dir/deploy.lock" ] || fail 'unsafe deployment lock'
exec 9>"$dir/deploy.lock"
flock -w 20 9 || fail 'deployment lock timeout'
exe=$dir/host-@WR_VERSION@-$digest
tmp=
# Invoked indirectly by the EXIT trap.
# shellcheck disable=SC2317
cleanup() { if [ -n "$tmp" ]; then rm -f -- "$tmp"; fi; }
trap cleanup EXIT
trap 'exit 1' HUP INT TERM PIPE
verify() {
    [ ! -L "$1" ] && [ -f "$1" ] && [ "$(wc -c < "$1")" = "$size" ] || return 1
    found=$(sha256sum "$1"); found=${found%% *}
    [ "$found" = "$digest" ]
}
if [ -e "$exe" ] || [ -L "$exe" ]; then
    if ! verify "$exe" || [ "$(stat -c %u:%a "$exe")" != "$uid:700" ]; then fail 'cached host verification failed; preserve live desktop and repair cache explicitly'; fi
    printf 'SWRBOOT/1 cached\n'
else
    tmp=$(mktemp "$dir/.upload.XXXXXXXXXX")
    printf 'SWRBOOT/1 upload\n'
    timeout 25 dd bs=65536 count="$size" iflag=count_bytes,fullblock of="$tmp" status=none || fail 'upload interrupted'
    verify "$tmp" || fail 'uploaded host verification failed'
    chmod 700 "$tmp"
    "$tmp" --version >/dev/null || fail 'installation directory does not permit executable host'
    mv -n -- "$tmp" "$exe"
    rm -f -- "$tmp"; tmp=
fi
"$exe" --version >/dev/null || fail 'installed host cannot execute'
printf 'SWRBOOT/1 staged\n'
IFS=' ' read -r magic verb count || exit 1
[ "$magic" = SWRARGS/1 ] || fail 'invalid argument envelope'
case "$verb" in connect|start|attach|status|exec|stop) ;; *) fail 'invalid verb';; esac
case "$count" in ''|*[!0-9]*) fail 'invalid argc';; esac
[ "$count" -le 64 ] || fail 'too many arguments'
set --
total=0
while [ "$count" -gt 0 ]; do
    IFS=' ' read -r length encoded || exit 1
    case "$length" in ''|*[!0-9]*) fail 'invalid argument length';; esac
    [ "$length" -le 65536 ] || fail 'argument too long'
    if ! arg=$(printf %s "$encoded" | base64 -d && printf .); then fail 'invalid argument encoding'; fi
    arg=${arg%.}
    [ "${#arg}" = "$length" ] || fail 'argument length mismatch'
    total=$((total + length + 4)); [ "$total" -le 65532 ] || fail 'arguments too large'
    set -- "$@" "$arg"
    count=$((count - 1))
done
# Refuse cross-version control. The owner is discovered through its validated
# socket; its reported PID is never used to send a signal.
status=0; observed=$("$exe" status) || status=$?
tries=0
while [ "$status" = 0 ] && [ "$observed" = 'WAYREMOTE/1 starting' ] && [ "$tries" -lt 40 ]; do
    sleep .05; tries=$((tries + 1)); observed=$("$exe" status) || status=$?
done
if [ "$status" = 0 ] && [ "$observed" != 'WAYREMOTE/1 absent' ]; then
    pid=${observed##* pid=}
    case "$pid" in ''|*[!0-9]*) fail 'cannot verify current desktop version';; esac
    running=$(sha256sum "/proc/$pid/exe") || fail 'cannot verify current desktop executable'
    running=${running%% *}
    [ "$running" = "$digest" ] || fail 'desktop version mismatch: use the matching client to attach or stop it'
elif [ "$status" != 0 ]; then
    fail 'desktop discovery/version mismatch: use the matching client; no desktop was changed'
fi
if [ "$locale_set" = x ]; then LC_ALL=$saved_locale; export LC_ALL; else unset LC_ALL; fi
if [ "$verb" = connect ]; then
    if [ "$#" -gt 0 ]; then (exec 9>&-; "$exe" start -- "$@") >/dev/null || exit $?; else (exec 9>&-; "$exe" start) >/dev/null || exit $?; fi
    verb=attach; set --
fi
printf 'SWRBOOT/1 run\n'
export SSH_WAYREMOTE_CONFIRM_EXIT=1
if [ "$verb" = attach ]; then
    flock -u 9; exec 9>&-
    exec "$exe" attach
fi
result=0
if [ "$#" -gt 0 ]; then (exec 9>&-; "$exe" "$verb" -- "$@") || result=$?; else (exec 9>&-; "$exe" "$verb") || result=$?; fi
exit "$result"
