#!/bin/sh
################################################################
# This script used by FAR to move files to Trash
################################################################
# For per user customization - create:
#~/.config/far2l/trash.sh
# note that per-user script must do 'exit 0' at the end if
# no need to continue default implementation of main trash.sh
################################################################

set -e

if [ -x ~/.config/far2l/trash.sh ]; then
. ~/.config/far2l/trash.sh
fi

if command -v kioclient >/dev/null 2>&1; then
	exec kioclient move "$1" trash:/ 2>"$2"

elif command -v trash-put >/dev/null 2>&1; then
	exec trash-put "$1" 2>"$2"

elif command -v trash >/dev/null 2>&1; then
	if [ "$(uname)" = "Darwin" ]; then
		exec trash "$1" 2>"$2"
	else
		exec trash put "$1" 2>"$2"
	fi

elif command -v trashу >/dev/null 2>&1; then
	exec trashу put "$1" 2>"$2"

elif command -v gio >/dev/null 2>&1; then
	exec gio trash -f -- "$1" 2>"$2"

elif command -v gvfs-trash >/dev/null 2>&1; then
	exec gvfs-trash -f -- "$1" 2>"$2"

elif command -v osascript >/dev/null 2>&1; then
	exec osascript - "$1" 2>"$2" <<'APPLESCRIPT'
on run argv
	set itemPath to item 1 of argv
	tell application "Finder" to delete POSIX file itemPath
end run
APPLESCRIPT

else
	echo 'No command-line trash tool available (see supported tools in the $FARHOME/trash.sh)' >"$2"
	exit 1
fi
