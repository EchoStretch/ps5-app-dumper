#!/bin/bash
# Fetches a dump from a PS5 that runs senddump.elf, as one stream.
#   fetch-dump.sh IP                     list the dumps
#   fetch-dump.sh IP NAME FOLDER [tar]   fetch one into FOLDER; with "tar" as a single file
#   fetch-dump.sh IP QUIT                end the sender
PORT=${PORT:-9056}; ip=$1; name=$2; dest=$3
[ -n "$ip" ] || { sed -n 2,6p "$0"; exit 1; }
ask() { printf '%s\n' "$1" | nc "$ip" "$PORT"; }
[ -n "$name" ] || { ask LIST; exit; }
[ "$name" = QUIT ] && { ask QUIT; exit; }
[ -d "$dest" ] || { echo "not a folder: $dest"; exit 1; }
[ -e "$dest/$name" ] || [ -e "$dest/$name.tar" ] && { echo "$name is in $dest already - move it away first"; exit 1; }
if [ "$4" = tar ]; then
    ask "$name" > "$dest/$name.tar.part"
    info=$(tail -c 65536 "$dest/$name.tar.part" | grep -a -A2 '^files [0-9]*$\|files [0-9]*$' | tr -d '\0' | grep -aoE '(files|bytes|errors) [0-9]+')
    have=$(tar -tvf "$dest/$name.tar.part" 2>/dev/null | awk '/^-/ && $NF != ".transfer-info" {n++} END {print n+0}')
else
    tmp=$(mktemp -d "$dest/.fetch-XXXXXX") || exit 1
    ask "$name" | tar -xf - -C "$tmp" --no-same-owner --no-same-permissions
    info=$(cat "$tmp/.transfer-info" 2>/dev/null)
    have=$(find "$tmp/$name" -type f 2>/dev/null | wc -l)
fi
want=$(echo "$info" | awk '$1=="files"{print $2}'); errors=$(echo "$info" | awk '$1=="errors"{print $2}')
if [ -n "$want" ] && [ "$want" = "$have" ] && [ "$errors" = 0 ]; then
    if [ "$4" = tar ]; then mv "$dest/$name.tar.part" "$dest/$name.tar"
    else mv "$tmp/$name" "$dest/$name" && rm -f "$tmp/.transfer-info" && rmdir "$tmp"; fi
    echo "OK: $name, $have files"
else
    echo "INCOMPLETE: got $have of ${want:-an unknown number of} files, ${errors:-?} read errors. What arrived is in ${tmp:-$dest/$name.tar.part}"
    exit 1
fi
