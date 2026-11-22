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

reject()
{
	start_pane reject 80 5 "\033]7501;state=idle:title=b2s=\007\033]7501;$1\007"
	check_status reject: 'idle|||ok'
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
	report 'state=done:title=' 'done|||'
	# A title that does not decode, has a control character or is too long
	# discards the report.
	for title in '_' 'A' 'AA==' '/w==' 'YQpi' 'YQli' 'YX9i' 'YcKbYg=='; do
		reject "state=done:title=$title"
	done
	decoded=$(printf '%192s' '' | tr ' ' a)
	encoded=$(printf '%s' "$decoded" | base64 | tr -d '\n')
	report "state=done:title=$encoded" "done|||$decoded"
	encoded=$(printf '%sx' "$decoded" | base64 | tr -d '\n')
	reject "state=done:title=$encoded"
	reject "state=done:title=$(printf '%0257d' 0)"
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

syntax()
{
	format='#{pane_program_state}|#{pane_program_name}|#{pane_program_kind}|#{pane_program_progress}'
	while read -r body expected; do
		start_pane syntax 80 5 "\033]7501;$body\007"
		actual=$($TMUX display-message -p -t syntax: "$format") || exit 1
		if [ "$actual" != "$expected" ]; then
			echo "FAIL: $body: expected <$expected>, got <$actual>"
			exit_status=1
		fi
	done <<-'END'
	state=blocked:app=cc:kind=auth:progress=5 blocked|cc|auth|5
	state=blocked:APP=cc:Kind=auth:progress2=5:a-b=c blocked|||
	state=blocked:app=c!c:kind=au$th:progress=5~ blocked|||
	state=blocked:app=c~c:kind=auth blocked||auth|
	state=working:state=do!ne working|||
	state=working:state=d(one):app=cc working|cc||
	state=done:app=a,b done|||
	state=done:app=a=b done|||
	state=done:app=A_z.+-9 done|A_z.+-9||
	state=done:app=cc:app=c/c done|||
	state=done:app=c/c:app=cc done|cc||
	state=done:app= done|||
	state=wor!king |||
	END
}

limits()
{
	# The sequence may be up to 4096 bytes: 7 for the start, the report
	# (of which 13 are before the padding here) and the BEL or ST.
	report "state=done:x=$(printf '%04075d' 0)" 'done|||'
	report "state=done:x=$(printf '%04076d' 0)" '|||'
	start_pane limits 80 5 "\033]7501;state=done:x=$(printf '%04074d' 0)\033\\"
	check_status limits: 'done|||'
	start_pane limits 80 5 "\033]7501;state=done:x=$(printf '%04075d' 0)\033\\"
	check_status limits: '|||'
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

check_count()
{
	actual=$($TMUX display-message -p -t "$1" '#{pane_program_state}|#{pane_program_count}') || exit 1
	if [ "$actual" != "$2" ]; then
		echo "FAIL: $1: expected <$2>, got <$actual>"
		exit_status=1
	fi
}

count()
{
	start_pane count 80 5 "$1"
	check_count count: "$2"
}

records()
{
	count '' '|0'
	count '\033]7501;state=idle\007' 'idle|1'
	# A report with an ID is kept but does not change the pane status.
	count '\033]7501;state=done:id=a\007' '|1'
	count '\033]7501;state=idle\007\033]7501;state=done:id=a\007\033]7501;state=error: id = b/c \007' 'idle|3'
	count '\033]7501;state=done:id=a\007\033]7501;state=working:id=a\007' '|1'
	# An ID is up to eight segments of up to 32 characters.
	segment=$(printf '%032d' 0)
	count "\033]7501;state=done:id=1/2/3/4/5/6/7/8\007\033]7501;state=done:id=$segment/A_z.+-\007" '|2'
	for id in 'a//b' '/a' 'a/' '1/2/3/4/5/6/7/8/9' 'job!1' 'a,b' "${segment}0" \
	    "$segment/$segment/$segment/${segment}"; do
		count "\033]7501;state=idle\007\033]7501;state=done:id=$id\007" 'idle|1'
	done
	# The last ID is used and a bad one discards the report.
	count '\033]7501;state=done:id=a:id=b\007\033]7501;state=clear:id=a\007' '|1'
	count '\033]7501;state=done:id=a:id=\007' '|0'
	# Clear removes the ID and any below it; with no ID removes them all.
	all='\033]7501;state=done\007\033]7501;state=done:id=a/b\007\033]7501;state=done:id=a\007\033]7501;state=done:id=ab\007'
	count "$all" 'done|4'
	count "$all\033]7501;state=clear:id=a\007" 'done|2'
	count "$all\033]7501;state=clear:id=a/b\007" 'done|3'
	count "$all\033]7501;state=clear:id=c\007" 'done|4'
	count "$all\033]7501;state=clear\007" '|0'
	count '\033]7501;state=done:id=a\007\033]7501;state=clear\007' '|0'
}

limit()
{
	# Only 255 IDs are kept and the least recently used is dropped. The
	# pane status is not one of them.
	seq='\033]7501;state=idle\007'
	i=0
	while [ "$i" -lt 255 ]; do
		seq="$seq\\033]7501;state=idle:id=r$i\\007"
		i=$((i + 1))
	done
	count "$seq" 'idle|256'
	count "$seq\\033]7501;state=idle:id=new\\007" 'idle|256'
	# r0 was dropped so clearing it changes nothing.
	count "$seq\\033]7501;state=idle:id=new\\007\\033]7501;state=clear:id=r0\\007" 'idle|256'
	# A repeated report still counts as use, so r1 is dropped instead.
	count "$seq\\033]7501;state=idle:id=r0\\007\\033]7501;state=idle:id=new\\007\\033]7501;state=clear:id=r0\\007" 'idle|255'
	count "$seq\\033]7501;state=idle:id=r0\\007\\033]7501;state=idle:id=new\\007\\033]7501;state=clear:id=r1\\007" 'idle|256'
}

record_lifecycle()
{
	all='\033]7501;state=working\007'
	for state in idle working done blocked error; do
		all="$all\033]7501;state=$state:id=$state\007"
	done
	count "$all" 'working|6'
	count "$all\033]133;A\007" '|2'
	count "$all\033]133;A\007\033]7501;state=clear:id=done\007" '|1'
	count "$all\033]133;A\007\033]7501;state=clear:id=idle\007" '|2'
	count "$all\033c" '|0'
	count "$all\033[!p" 'working|6'
	start_pane respawn 80 5 "$all"
	$TMUX respawn-pane -k -t respawn: "printf '\033]2;respawned\007'; $INPUT_HOLD" || exit 1
	wait_for_output respawned $TMUX display-message -p -t respawn: '#{pane_title}' || exit 1
	check_count respawn: '|0'
	start_pane dead 80 5 ''
	$TMUX set-option -w -t dead: remain-on-exit on || exit 1
	$TMUX respawn-pane -k -t dead: "printf '$all'" || exit 1
	wait_for_output 1 $TMUX display-message -p -t dead: '#{pane_dead}' || exit 1
	check_count dead: '|2'
}

record_hook()
{
	# The hook gets the ID and a name from the nearest ID above if the
	# report has none.
	start_pane hook 80 5 ''
	$TMUX set-option -g @log '' || exit 1
	$TMUX set-hook -g pane-program-status "set-option -gF @log '#{@log}[#{hook_program_id}:#{hook_program_state}:#{hook_program_kind}:#{hook_program_progress}:#{hook_program_name}:#{hook_program_title}:#{hook_program_message}]'" || exit 1
	seq='\033]7501;state=working:id=x/y/z\007'
	seq="$seq\\033]7501;state=idle:app=cc\\007"
	seq="$seq\\033]7501;state=blocked:kind=auth:progress=5:title=dA==:msg=aGk=:id=x/y\\007"
	seq="$seq\\033]7501;state=blocked:kind=auth:progress=5:title=dA==:msg=aGk=:id=x/y\\007"
	seq="$seq\\033]7501;state=done:app=xx:id=x\\007"
	seq="$seq\\033]7501;state=done:id=x/y/z\\007"
	seq="$seq\\033]7501;state=done:app=zz:id=x/y/z\\007"
	seq="$seq\\033]7501;state=clear:id=q\\007"
	seq="$seq\\033]7501;state=clear:id=x/y\\007"
	seq="$seq\\033]7501;state=clear\\007"
	$TMUX respawn-pane -k -t hook: "printf '$seq'; $INPUT_HOLD" || exit 1
	wait_for_output '[x/y/z:working:::::][:idle:::cc::][x/y:blocked:auth:5:cc:t:hi][x:done:::xx::][x/y/z:done:::xx::][x/y/z:done:::zz::][x/y:clear:::::][:clear:::::]' $TMUX show-options -gv @log || exit 1
	$TMUX set-hook -gu pane-program-status || exit 1
}

exited()
{
	# Working and blocked must go when the process exits, even if
	# something else still has the pty open so there is no EOF yet.
	start_pane exited 80 5 ''
	$TMUX set-option -w -t exited: remain-on-exit on || exit 1
	$TMUX respawn-pane -k -t exited: "printf '\033]7501;state=working\007\033]7501;state=blocked:id=b\007\033]7501;state=done:id=d\007'; (trap '' HUP; sleep 8) & sleep 0.2; exit 0" || exit 1
	sleep 3
	check_count exited: '|1'
}

report_time()
{
	# Every report sets the time, even one that changes nothing else and
	# so does not run the hook.
	start_pane times 80 5 ''
	[ -z "$($TMUX display-message -p -t times: '#{pane_program_time}')" ] || fail 'time with no status'
	$TMUX set-option -g @log '' || exit 1
	$TMUX set-hook -g pane-program-status "set-option -gF @log '#{@log}[#{hook_program_id}:#{hook_program_state}:#{?hook_program_time,t,}]'" || exit 1
	body='\033]7501;state=working\007\033]7501;state=working:id=a\007'
	$TMUX respawn-pane -k -t times: "printf '$body\033]2;first\007'; $TMUX wait-for times; printf '$body\033]2;second\007'; $TMUX wait-for times; printf '\033]7501;state=clear\007\033]2;third\007'; $INPUT_HOLD" || exit 1
	wait_for_output first $TMUX display-message -p -t times: '#{pane_title}' || exit 1
	before=$($TMUX display-message -p -t times: '#{pane_program_time}')
	set -- $($TMUX display-message -p -t times: '#{J:#{program_time} }')
	if [ -z "$before" ] || [ $# -ne 2 ] || [ "$1" -lt "$before" ] || [ "$2" -lt "$before" ]; then
		echo "FAIL: first times <$before> <$*>"
		exit_status=1
	fi
	sleep 1.1
	$TMUX wait-for -S times || exit 1
	wait_for_output second $TMUX display-message -p -t times: '#{pane_title}' || exit 1
	after=$($TMUX display-message -p -t times: '#{pane_program_time}')
	set -- $($TMUX display-message -p -t times: '#{J:#{program_time} }')
	if [ -z "$after" ] || [ "$after" -le "$before" ] || [ $# -ne 2 ] || [ "$1" -le "$before" ] || [ "$2" -le "$before" ]; then
		echo "FAIL: second times <$before> <$after> <$*>"
		exit_status=1
	fi
	$TMUX wait-for -S times || exit 1
	wait_for_output third $TMUX display-message -p -t times: '#{pane_title}' || exit 1
	wait_for_output '[:working:t][a:working:t][:clear:]' $TMUX show-options -gv @log || exit 1
	actual=$($TMUX display-message -p -t times: '<#{pane_program_time}#{J:#{program_time}}>')
	[ "$actual" = '<>' ] || fail "times after clear $actual"
	$TMUX set-hook -gu pane-program-status || exit 1
}

loop()
{
	format='#{J:[#{loop_index}#{?loop_last_flag,*,}:#{program_id}:#{program_state}:#{program_kind}:#{program_progress}:#{program_name}:#{program_title}:#{program_message}:#{pane_id}]}'
	check_loop()
	{
		actual=$($TMUX display-message -p -t "$1" "$format") || exit 1
		if [ "$actual" != "$2" ]; then
			echo "FAIL: $1: expected <$2>, got <$actual>"
			exit_status=1
		fi
	}
	start_pane loop 80 5 ''
	pane=$($TMUX display-message -p -t loop: '#{pane_id}')
	check_loop loop: ''
	# IDs are in order whatever the order of the reports and the pane
	# status is first; a name comes from the nearest above.
	seq='\033]7501;state=working:id=b/c\007'
	seq="$seq\\033]7501;state=done:id=z\\007"
	seq="$seq\\033]7501;state=blocked:kind=auth:progress=5:title=dA==:msg=aGk=:id=a\\007"
	seq="$seq\\033]7501;state=error:app=bb:id=b\\007"
	$TMUX respawn-pane -k -t loop: "printf '$seq\033]2;no-root\007'; $INPUT_HOLD" || exit 1
	wait_for_output no-root $TMUX display-message -p -t loop: '#{pane_title}' || exit 1
	check_loop loop: "[0:a:blocked:auth:5::t:hi:$pane][1:b:error:::bb:::$pane][2:b/c:working:::bb:::$pane][3*:z:done::::::$pane]"
	$TMUX respawn-pane -k -t loop: "printf '$seq\033]7501;state=idle:app=cc:msg=IyNoZXJl\007\033]2;root\007'; $INPUT_HOLD" || exit 1
	wait_for_output root $TMUX display-message -p -t loop: '#{pane_title}' || exit 1
	check_loop loop: "[0::idle:::cc::##here:$pane][1:a:blocked:auth:5:cc:t:hi:$pane][2:b:error:::bb:::$pane][3:b/c:working:::bb:::$pane][4*:z:done:::cc:::$pane]"
	# All panes at once.
	actual=$($TMUX list-panes -t loop: -F '#{pane_id} #{J:#{program_id}=#{program_state} }') || exit 1
	[ "$actual" = "$pane =idle a=blocked b=error b/c=working z=done " ] || fail "list-panes <$actual>"
}

case ${1-all} in
all) groups='fields titles lifecycle syntax limits option hook records limit record_lifecycle record_hook exited report_time loop' ;;
fields|titles|lifecycle|syntax|limits|option|hook|records|limit|record_lifecycle|record_hook|exited|report_time|loop) groups=$1 ;;
*) echo "unknown group: $1" >&2; exit 1 ;;
esac
for group in $groups; do
	$group || exit 1
	[ "$exit_status" -eq 0 ] || exit "$exit_status"
	echo "PASS: $group"
done
exit "$exit_status"
