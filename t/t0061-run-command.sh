#!/bin/sh
#
# Copyright (c) 2009 Ilari Liusvaara
#

test_description='Test run command'

. ./test-lib.sh

cat >hello-script <<-EOF
	#!$SHELL_PATH
	cat hello-script
EOF

test_expect_success MINGW 'subprocess inherits only std handles' '
	test-tool run-command inherited-handle
'

test_expect_success 'start_command reports ENOENT (slash)' '
	test-tool run-command start-command-ENOENT ./does-not-exist 2>err &&
	test_grep "\./does-not-exist" err
'

test_expect_success 'start_command reports ENOENT (no slash)' '
	test-tool run-command start-command-ENOENT does-not-exist 2>err &&
	test_grep "does-not-exist" err
'

test_expect_success 'run_command can run a command' '
	cat hello-script >hello.sh &&
	chmod +x hello.sh &&
	test-tool run-command run-command ./hello.sh >actual 2>err &&

	test_cmp hello-script actual &&
	test_must_be_empty err
'


test_lazy_prereq RUNS_COMMANDS_FROM_PWD '
	write_script runs-commands-from-pwd <<-\EOF &&
	true
	EOF
	runs-commands-from-pwd >/dev/null 2>&1
'

test_expect_success !RUNS_COMMANDS_FROM_PWD 'run_command is restricted to PATH' '
	write_script should-not-run <<-\EOF &&
	echo yikes
	EOF
	test_must_fail test-tool run-command run-command should-not-run 2>err &&
	test_grep "should-not-run" err
'

test_expect_success !MINGW 'run_command can run a script without a #! line' '
	cat >hello <<-\EOF &&
	cat hello-script
	EOF
	chmod +x hello &&
	test-tool run-command run-command ./hello >actual 2>err &&

	test_cmp hello-script actual &&
	test_must_be_empty err
'

test_expect_success 'run_command does not try to execute a directory' '
	test_when_finished "rm -rf bin1 bin2" &&
	mkdir -p bin1/greet bin2 &&
	write_script bin2/greet <<-\EOF &&
	cat bin2/greet
	EOF

	PATH=$PWD/bin1$PATH_SEP$PWD/bin2$PATH_SEP$PATH \
		test-tool run-command run-command greet >actual 2>err &&
	test_cmp bin2/greet actual &&
	test_must_be_empty err
'

test_expect_success POSIXPERM 'run_command passes over non-executable file' '
	test_when_finished "rm -rf bin1 bin2" &&
	mkdir -p bin1 bin2 &&
	write_script bin1/greet <<-\EOF &&
	cat bin1/greet
	EOF
	chmod -x bin1/greet &&
	write_script bin2/greet <<-\EOF &&
	cat bin2/greet
	EOF

	PATH=$PWD/bin1$PATH_SEP$PWD/bin2$PATH_SEP$PATH \
		test-tool run-command run-command greet >actual 2>err &&
	test_cmp bin2/greet actual &&
	test_must_be_empty err
'

test_expect_success POSIXPERM 'run_command reports EACCES' '
	cat hello-script >hello.sh &&
	chmod -x hello.sh &&
	test_must_fail test-tool run-command run-command ./hello.sh 2>err &&

	test_grep "fatal: cannot exec.*hello.sh" err
'

test_expect_success POSIXPERM,SANITY 'unreadable directory in PATH' '
	mkdir local-command &&
	test_when_finished "chmod u+rwx local-command && rm -fr local-command" &&
	git config alias.nitfol "!echo frotz" &&
	chmod a-rx local-command &&
	(
		PATH=./local-command$PATH_SEP$PATH &&
		git nitfol >actual
	) &&
	echo frotz >expect &&
	test_cmp expect actual
'

cat >expect <<-EOF
preloaded output of a child
Hello
World
preloaded output of a child
Hello
World
preloaded output of a child
Hello
World
preloaded output of a child
Hello
World
EOF

test_expect_success 'run_command runs in parallel with more jobs available than tasks' '
	test-tool run-command run-command-parallel 5 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>actual &&
	test_must_be_empty out &&
	test_cmp expect actual
'

test_expect_success 'run_command runs ungrouped in parallel with more jobs available than tasks' '
	test-tool run-command --ungroup run-command-parallel 5 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>err &&
	test_line_count = 8 out &&
	test_line_count = 4 err
'

test_expect_success 'run_command runs in parallel with as many jobs as tasks' '
	test-tool run-command run-command-parallel 4 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>actual &&
	test_must_be_empty out &&
	test_cmp expect actual
'

test_expect_success 'run_command runs ungrouped in parallel with as many jobs as tasks' '
	test-tool run-command --ungroup run-command-parallel 4 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>err &&
	test_line_count = 8 out &&
	test_line_count = 4 err
'

test_expect_success 'run_command runs in parallel with more tasks than jobs available' '
	test-tool run-command run-command-parallel 3 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>actual &&
	test_must_be_empty out &&
	test_cmp expect actual
'

test_expect_success 'run_command runs ungrouped in parallel with more tasks than jobs available' '
	test-tool run-command --ungroup run-command-parallel 3 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>err &&
	test_line_count = 8 out &&
	test_line_count = 4 err
'

wait_for_line_count () {
	expected=$1 &&
	file=$2 &&

	for i in $(test_seq 1 100)
	do
		if test "$(wc -l <"$file")" -eq "$expected"
		then
			return 0
		fi &&
		sleep 0.1
	done &&
	return 1
}

cleanup_parallel () {
	touch release
	if test -n "$parallel_pid"
	then
		wait "$parallel_pid"
	fi
}

test_expect_success 'a command started early is taken over' '
	write_script early <<-\EOF &&
	echo "started$EARLY $*" >>early.log
	sed "s/^/got /"
	EOF
	test_when_finished "rm -f early.log" &&
	test-tool run-command start-early ./early one "two three" >actual &&
	echo "got hello" >expect &&
	test_cmp expect actual &&
	echo "started early one two three" >expect &&
	test_cmp expect early.log
'

test_expect_success 'a command with other arguments starts anew' '
	test_when_finished "rm -f early.log" &&
	test-tool run-command start-early-unused ./early one >actual &&
	echo "got hello" >expect &&
	test_cmp expect actual &&
	grep "^started one other$" early.log
'

test_expect_success MINGW 'setup poll descriptor limit test' '
	write_script wait-for-release <<-\EOF
	echo started >>"$1"
	if test "$3" = stdin
	then
		while read line
		do
			:
		done
	fi
	while ! test -e "$2"
	do
		sleep 0.1
	done
	EOF
'

test_expect_success MINGW 'run_command uses full poll limit without stdin' '
	: >started &&
	rm -f release &&
	{
		test-tool run-command run-command-parallel --tasks=40 40 \
			./wait-for-release "$PWD/started" "$PWD/release" \
			>out 2>err &
		parallel_pid=$!
	} &&
	test_when_finished cleanup_parallel &&
	wait_for_line_count 40 started &&
	touch release &&
	wait "$parallel_pid" &&
	parallel_pid=
'

test_expect_success MINGW 'run_command limits children with stdin pipes' '
	: >started &&
	rm -f release &&
	{
		test-tool run-command run-command-stdin --tasks=40 40 \
			./wait-for-release "$PWD/started" "$PWD/release" stdin \
			>out 2>err &
		parallel_pid=$!
	} &&
	test_when_finished cleanup_parallel &&
	wait_for_line_count 31 started &&
	sleep 1 &&
	test_line_count = 31 started &&
	touch release &&
	wait "$parallel_pid" &&
	parallel_pid= &&
	test_line_count = 40 started
'

test_expect_success 'run_command listens to stdin' '
	cat >expect <<-\EOF &&
	preloaded output of a child
	listening for stdin:
	sample stdin 1
	sample stdin 0
	preloaded output of a child
	listening for stdin:
	sample stdin 1
	sample stdin 0
	preloaded output of a child
	listening for stdin:
	sample stdin 1
	sample stdin 0
	preloaded output of a child
	listening for stdin:
	sample stdin 1
	sample stdin 0
	EOF

	write_script stdin-script <<-\EOF &&
	echo "listening for stdin:"
	while read line
	do
		echo "$line"
	done
	EOF
	test-tool run-command run-command-stdin 2 ./stdin-script 2>actual &&
	test_cmp expect actual
'

cat >expect <<-EOF
preloaded output of a child
asking for a quick stop
preloaded output of a child
asking for a quick stop
preloaded output of a child
asking for a quick stop
EOF

test_expect_success 'run_command is asked to abort gracefully' '
	test-tool run-command run-command-abort 3 false >out 2>actual &&
	test_must_be_empty out &&
	test_cmp expect actual
'

test_expect_success 'run_command is asked to abort gracefully (ungroup)' '
	test-tool run-command --ungroup run-command-abort 3 false >out 2>err &&
	test_must_be_empty out &&
	test_line_count = 6 err
'

cat >expect <<-EOF
no further jobs available
EOF

test_expect_success 'run_command outputs ' '
	test-tool run-command run-command-no-jobs 3 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>actual &&
	test_must_be_empty out &&
	test_cmp expect actual
'

test_expect_success 'run_command outputs (ungroup) ' '
	test-tool run-command --ungroup run-command-no-jobs 3 sh -c "printf \"%s\n%s\n\" Hello World" >out 2>err &&
	test_must_be_empty out &&
	test_cmp expect err
'

test_trace () {
	expect="$1"
	shift
	GIT_TRACE=1 test-tool run-command "$@" run-command true 2>&1 >/dev/null | \
		sed -e 's/.* run_command: //' -e '/trace: .*/d' \
			-e '/RUNTIME_PREFIX requested/d' >actual &&
	echo "$expect true" >expect &&
	test_cmp expect actual
}

test_expect_success 'GIT_TRACE with environment variables' '
	test_trace "abc=1 def=2" env abc=1 env def=2 &&
	test_trace "abc=2" env abc env abc=1 env abc=2 &&
	test_trace "abc=2" env abc env abc=2 &&
	(
		abc=1 && export abc &&
		test_trace "def=1" env abc=1 env def=1
	) &&
	(
		abc=1 && export abc &&
		test_trace "def=1" env abc env abc=1 env def=1
	) &&
	test_trace "def=1" env non-exist env def=1 &&
	test_trace "abc=2" env abc=1 env abc env abc=2 &&
	(
		abc=1 def=2 && export abc def &&
		test_trace "unset abc def;" env abc env def
	) &&
	(
		abc=1 def=2 && export abc def &&
		test_trace "unset def; abc=3" env abc env def env abc=3
	) &&
	(
		abc=1 && export abc &&
		test_trace "unset abc;" env abc=2 env abc
	)
'

test_expect_success MINGW 'verify curlies are quoted properly' '
	: force the rev-parse through the MSYS2 Bash &&
	git -c alias.r="!git rev-parse" r -- a{b}c >actual &&
	cat >expect <<-\EOF &&
	--
	a{b}c
	EOF
	test_cmp expect actual
'

test_expect_success MINGW 'can spawn .bat with argv[0] containing spaces' '
	bat="$TRASH_DIRECTORY/bat with spaces in name.bat" &&

	# Every .bat invocation will log its arguments to file "out"
	rm -f out &&
	echo "echo %* >>out" >"$bat" &&

	test-tool run-command run-command "$bat" "arg with spaces" &&
	test_grep "arg with spaces" out
'

test_expect_success MINGW 'simple shell commands run without a shell' '
	test_config alias.len "!expr  length" &&
	GIT_TRACE="$PWD/trace" git len abc >actual &&
	echo 3 >expect &&
	test_cmp expect actual &&
	test_grep "start_command: expr length abc" trace &&

	rm trace &&
	GIT_TRACE="$PWD/trace" git len https://a.invalid/b >actual &&
	echo 19 >expect &&
	test_cmp expect actual &&
	test_grep "start_command: expr length https://a.invalid/b" trace &&

	git len "~" >actual &&
	echo 1 >expect &&
	test_cmp expect actual
'

test_expect_success MINGW 'simple shell commands get POSIX paths converted' '
	test_when_finished "git rm -f --cached added" &&
	echo added >added &&
	git add added &&
	GIT_EXTERNAL_DIFF="git rev-parse --sq-quote" \
		git diff --cached -- added >actual &&
	test_grep "nul" actual &&
	test_grep ! "/dev/null" actual
'

test_expect_success MINGW 'scripts and POSIX paths still run through a shell' '
	write_script simple-cmd <<-\EOF &&
	printf "%s\n" "$@"
	EOF
	test_config alias.script "!simple-cmd first" &&
	PATH="$PWD:$PATH" GIT_TRACE="$PWD/trace" git script second >actual &&
	printf "%s\n" first second >expect &&
	test_cmp expect actual &&
	test_grep "start_command: .*sh.* -c " trace &&

	rm trace &&
	test_config alias.posix "!/usr/bin/expr length" &&
	GIT_TRACE="$PWD/trace" git posix abc >actual &&
	echo 3 >expect &&
	test_cmp expect actual &&
	test_grep "start_command: .*sh.* -c " trace
'

test_expect_success 'shell builtins and syntax still run through a shell' '
	rm -f trace &&
	test_config alias.builtin "!echo first" &&
	GIT_TRACE="$PWD/trace" git builtin second >actual &&
	echo first second >expect &&
	test_cmp expect actual &&
	test_grep "start_command: .*sh.* -c " trace
'

test_lazy_prereq LAZY_IMPORTS '
	test_have_prereq MINGW &&
	test x86_64 = "$(uname -m)"
'

# Import tables have these names in upper case. The names that Git loads the
# DLLs by at run time are in lower case.
test_expect_success LAZY_IMPORTS 'Git does not load rarely needed DLLs at start' '
	for dll in ADVAPI32 USERENV WS2_32
	do
		test_grep ! -a "$dll\.dll" "$GIT_BUILD_DIR/git$X" || return 1
	done
'

# Prints a request for "git --prestart".
# Usage: prestart_request <directory> <number of variables> [<name>=<value>...] [<argument>...]
prestart_request () {
	perl -e '
		my ($dir, $nr, @strings) = @ARGV;
		my @env = splice(@strings, 0, $nr);
		my $body = pack("V/a*", $dir);
		for my $list (\@env, \@strings) {
			$body .= pack("V", scalar @$list);
			$body .= pack("V/a*", $_) for @$list;
		}
		binmode(STDOUT);
		print "GPS1", pack("V/a*", $body);
	' "$@"
}

test_expect_success MINGW,PERL_TEST_HELPERS 'prestarted Git runs the command that it is sent' '
	git init prestart &&
	echo content >input &&
	git hash-object input >expect &&
	{
		prestart_request "$(pwd)/prestart" 1 GIT_CONFIG_NOSYSTEM=1 \
			hash-object -w --stdin &&
		cat input
	} | GIT_DIR=nonexistent "$GIT_BUILD_DIR/git$X" --prestart >actual &&
	test_cmp expect actual &&
	git -C prestart cat-file blob "$(cat actual)" >output &&
	test_cmp input output
'

test_expect_success MINGW,PERL_TEST_HELPERS 'prestarted Git gets the environment that it is sent' '
	prestart_request "$(pwd)/prestart" 4 GIT_CONFIG_NOSYSTEM=1 \
		GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=a.b "GIT_CONFIG_VALUE_0=c d" \
		config get a.b >request &&
	GIT_CONFIG_KEY_0=x.y "$GIT_BUILD_DIR/git$X" --prestart <request >actual &&
	echo "c d" >expect &&
	test_cmp expect actual
'

test_expect_success MINGW 'prestarted Git exits quietly when it is not needed' '
	"$GIT_BUILD_DIR/git$X" --prestart </dev/null >actual 2>&1 &&
	test_must_be_empty actual
'

test_expect_success MINGW,PERL_TEST_HELPERS 'prestarted Git refuses an incomplete request' '
	prestart_request "$(pwd)/prestart" 0 version >request &&
	test_copy_bytes $(($(test_file_size request) - 1)) <request >incomplete &&
	test_expect_code 128 "$GIT_BUILD_DIR/git$X" --prestart <incomplete 2>err &&
	test_grep "malformed request" err &&
	test_expect_code 129 git --prestart version <request
'

test_done
