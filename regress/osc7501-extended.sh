#!/bin/sh

. ./input-common.inc
LC_ALL=C.UTF-8
export LC_ALL
FORMAT='#{pane_program_state}|#{pane_program_kind}|#{pane_program_progress}|#{pane_program_title}'

check_status()
{
	actual=$($TMUX display-message -p -t "$1" "$FORMAT") || exit 1
	if [ "$actual" != "$2" ]; then
		echo "FAIL: $1: expected <$2>, got <$actual>"
		exit_status=1
	fi
}

report()
{
	start_pane report 80 5 "\033]7501;$1\007"
	check_status report: "$2"
}

fields()
{
	report 'state=blocked:kind=permission:progress=10:title=ZGVwbG95' 'blocked|permission|10|deploy'
	for kind in permission question auth; do
		report "state=blocked:kind=$kind" "blocked|$kind||"
	done
	report 'state=working:progress=0' 'working||0|'
	report 'state=working:progress=100' 'working||100|'
	report 'state=working:progress=007' 'working||7|'
	# The kind only applies to blocked and progress to working or blocked.
	report 'state=working:kind=permission:progress=40' 'working||40|'
	for state in idle done error; do
		report "state=$state:kind=auth:progress=40:title=ZGVwbG95" "$state|||deploy"
	done
	# Unknown or out of range values are ignored but the report applies.
	report 'state=blocked:kind=coffee:progress=101' 'blocked|||'
	report 'state=working:progress=-1' 'working|||'
	report 'state=working:progress=1x' 'working|||'
	report 'state=blocked:kind=:progress=' 'blocked|||'
	# The last of a repeated key is used.
	report 'state=blocked:kind=auth:kind=question:progress=1:progress=2:title=YQ==:title=Yg==' 'blocked|question|2|b'
	# A report replaces all of the previous one.
	start_pane replace 80 5 '\033]7501;state=blocked:kind=auth:progress=5:title=YQ==\007\033]7501;state=working\007'
	check_status replace: 'working|||'
	start_pane clear 80 5 '\033]7501;state=blocked:kind=auth:progress=5:title=YQ==\007\033]7501;state=clear\007'
	check_status clear: '|||'
}

titles()
{
	report 'state=done:title=ZGVwbG95' 'done|||deploy'
	report 'state=done:title=ZGVwbG8' 'done|||deplo'
	report 'state=done:title=aMOpbGxv' 'done|||héllo'
	report 'state=done:title=IyhlY2hvIGhpKQ==' 'done|||_(echo hi)'
	# A title that is empty, does not decode or is too long is ignored.
	for title in '' '_' 'A' 'AA==' '/w=='; do
		report "state=done:title=$title" 'done|||'
	done
	decoded=$(printf '%192s' '' | tr ' ' a)
	encoded=$(printf '%s' "$decoded" | base64 | tr -d '\n')
	report "state=done:title=$encoded" "done|||$decoded"
	encoded=$(printf '%sx' "$decoded" | base64 | tr -d '\n')
	report "state=done:title=$encoded" 'done|||'
	report "state=done:title=$(printf '%0257d' 0)" 'done|||'
}

lifecycle()
{
	body='state=blocked:kind=auth:progress=5:title=YQ=='
	start_pane prompt 80 5 "\033]7501;$body\007\033]133;A\007"
	check_status prompt: '|||'
	start_pane prompt 80 5 "\033]7501;state=done:title=YQ==\007\033]133;A\007"
	check_status prompt: 'done|||a'
	start_pane reset 80 5 "\033]7501;$body\007\033c"
	check_status reset: '|||'
	start_pane respawn 80 5 "\033]7501;$body\007"
	$TMUX respawn-pane -k -t respawn: "printf '\033]2;respawned\007'; $INPUT_HOLD" || exit 1
	wait_for_output respawned $TMUX display-message -p -t respawn: '#{pane_title}' || exit 1
	check_status respawn: '|||'
}

option()
{
	REPLY=$(mktemp)
	start_pane option 80 5 ''
	$TMUX set-option -g allow-program-status off || exit 1
	$TMUX respawn-pane -k -t option: "stty raw -echo min 0 time 10; printf '\033]7501;state=working\007\033]7501;?\007\033[5n'; dd bs=1 count=4 2>/dev/null >'$REPLY'; printf '\033]2;query-done\007'; $INPUT_HOLD" || exit 1
	wait_for_output query-done $TMUX display-message -p -t option: '#{pane_title}' || exit 1
	printf '\033[0n' >"$EXP"
	cp "$REPLY" "$TMP"
	rm -f "$REPLY"
	cmp -s "$TMP" "$EXP" || fail 'option off reply'
	check_status option: '|||'
	# The option does not remove a status that is already set.
	$TMUX set-option -g allow-program-status on || exit 1
	start_pane option 80 5 '\033]7501;state=working\007'
	$TMUX set-option -p -t option: allow-program-status off || exit 1
	check_status option: 'working|||'
	$TMUX set-option -gu allow-program-status || exit 1
}

hook()
{
	# The hook runs when a report changes the status, including to clear
	# it, but not for a repeated report, a report that is discarded or a
	# clear when there is no status.
	start_pane hook 80 5 ''
	$TMUX set-option -g @log '' || exit 1
	$TMUX set-hook -g pane-program-status "set-option -gF @log '#{@log}[#{hook_pane}:#{hook_program_state}:#{hook_program_kind}:#{hook_program_progress}:#{hook_program_name}:#{hook_program_title}:#{hook_program_message}]'" || exit 1
	pane=$($TMUX display-message -p -t hook: '#{pane_id}')
	body='state=blocked:kind=auth:progress=5:app=cc:title=dA==:msg=aGk='
	$TMUX respawn-pane -k -t hook: "printf '\033]7501;state=clear\007\033]7501;$body\007\033]7501;$body\007\033]7501;state=future\007\033]7501;state=done\007\033]7501;state=clear\007\033]7501;state=clear\007'; $INPUT_HOLD" || exit 1
	wait_for_output "[$pane:blocked:auth:5:cc:t:hi][$pane:done:::::][$pane:clear:::::]" $TMUX show-options -gv @log || exit 1
	$TMUX set-hook -gu pane-program-status || exit 1
}

case ${1-all} in
all) groups='fields titles lifecycle option hook' ;;
fields|titles|lifecycle|option|hook) groups=$1 ;;
*) echo "unknown group: $1" >&2; exit 1 ;;
esac
for group in $groups; do
	$group || exit 1
	[ "$exit_status" -eq 0 ] || exit "$exit_status"
	echo "PASS: $group"
done
exit "$exit_status"
