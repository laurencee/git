#!/bin/sh

test_description='in-process git-credential-wincred

On Windows, Git runs its own git-credential-wincred in-process when a
helper configuration would run it from the built-in exec path.  These
tests copy git.exe into libexec/git-core directories, which Git takes as
its built-in exec path, and clear GIT_EXEC_PATH.

Tests that use the Windows Credential Manager run only with
GIT_TEST_WINCRED=true and contrib/credential/wincred built.  They store
entries for hosts under "wincred.invalid" and remove them.'

. ./test-lib.sh
. "$TEST_DIRECTORY"/lib-credential.sh

if ! test_have_prereq MINGW
then
	skip_all='git-credential-wincred is Windows-only'
	test_done
fi

HELPER_EXE="$GIT_BUILD_DIR/contrib/credential/wincred"
HELPER_EXE="$HELPER_EXE/git-credential-wincred.exe"

test_lazy_prereq WINCRED '
	test_bool_env GIT_TEST_WINCRED false &&
	test -f "$HELPER_EXE"
'

# Copy git.exe into the exec path of an installation in directory $1.
install_git () {
	mkdir -p "$1/libexec/git-core" &&
	cp "$GIT_BUILD_DIR/git.exe" "$1/libexec/git-core/"
}

# Run "git credential" from the installation $2 with the helper $3,
# tracing to "trace", and prefixed by $1.
run_cred () {
	must_fail=$1 &&
	exec_dir="$PWD/$2/libexec/git-core" &&
	helper=$3 &&
	shift 3 &&
	$must_fail env GIT_EXEC_PATH= GIT_TRACE2_EVENT="$(pwd)/trace" \
		PATH="$exec_dir:$PATH" \
		git -c credential.helper="$helper" credential "$@"
}

cred () {
	run_cred "" "$@"
}

cred_fails () {
	run_cred test_must_fail "$@"
}

test_expect_success 'setup' '
	mkdir bin &&
	install_git no-helper &&
	install_git fake-helper &&
	cp "$GIT_BUILD_DIR/t/helper/test-tool.exe" \
		fake-helper/libexec/git-core/git-credential-wincred.exe &&
	cp -R fake-helper other-helper &&
	write_script bin/git-credential-wincred <<-\EOF &&
	cat >/dev/null &&
	echo "$*" >>helper.log &&
	test "$1" = get || exit 0
	echo username=path-user
	echo password=path-pass
	EOF
	printf "protocol=https\nhost=a.invalid\nusername=a\rb\n" >cr-input
'

# A carriage return makes Git die before it runs or emulates the helper,
# so these tests never reach the Credential Manager.
for helper in wincred "!git-credential-wincred" "!git credential-wincred"
do
	test_expect_success "'$helper' checks values in-process" '
		test_when_finished "rm -f trace" &&
		cred_fails fake-helper "$helper" fill <cr-input 2>err &&
		test_grep "username contains carriage return" err &&
		test_grep ! "\"event\":\"child_start\"" trace
	'
done

for helper in "wincred --x" "!git-credential-wincred --x" \
	"!git-credential-wincred.exe" "!git  credential-wincred"
do
	test_expect_success "'$helper' runs as a process" '
		test_when_finished "rm -f trace" &&
		cred_fails fake-helper "$helper" fill <cr-input 2>err &&
		test_grep "username contains carriage return" err &&
		test_grep "\"event\":\"child_start\"" trace
	'
done

test_expect_success 'a script beside the helper makes it run as a process' '
	test_when_finished "rm -f helper.log trace" &&
	install_git script-helper &&
	# the shell would take the script for the helper if it came second
	cp bin/git-credential-wincred script-helper/libexec/git-core/ &&
	cp fake-helper/libexec/git-core/git-credential-wincred.exe \
		script-helper/libexec/git-core/ &&
	cred_fails script-helper "!git-credential-wincred" fill \
		<cr-input 2>err &&
	test_grep "username contains carriage return" err &&
	test_grep "\"event\":\"child_start\"" trace
'

test_expect_success 'an overridden exec path runs the helper as a process' '
	test_when_finished "rm -f trace" &&
	exec_dir="$PWD/fake-helper/libexec/git-core" &&
	other="$(pwd)/other-helper/libexec/git-core" &&
	test_must_fail env GIT_EXEC_PATH= GIT_TRACE2_EVENT="$(pwd)/trace" \
		PATH="$exec_dir:$PATH" git --exec-path="$other" \
		-c credential.helper=wincred credential fill <cr-input 2>err &&
	test_grep "username contains carriage return" err &&
	test_grep "\"event\":\"child_start\"" trace &&

	rm trace &&
	test_must_fail env GIT_EXEC_PATH="$other" \
		GIT_TRACE2_EVENT="$(pwd)/trace" PATH="$exec_dir:$PATH" \
		git -c credential.helper=wincred credential fill \
		<cr-input 2>err &&
	test_grep "username contains carriage return" err &&
	test_grep "\"event\":\"child_start\"" trace
'

for helper in wincred "!git-credential-wincred"
do
	test_expect_success "'$helper' runs the helper on PATH if not built" '
		test_when_finished "rm -f helper.log trace" &&
		cat >expect <<-\EOF &&
		protocol=https
		host=a.invalid
		username=path-user
		password=path-pass
		EOF
		printf "protocol=https\nhost=a.invalid\n" >input &&
		(
			PATH="$PWD/bin:$PATH" &&
			export PATH &&
			cred no-helper "$helper" fill <input >actual
		) &&
		test_cmp expect actual &&
		echo get >expect &&
		test_cmp expect helper.log
	'
done

# The helper process and the in-process helper, which must agree.
PROCESS="!\"$HELPER_EXE\""

proc () {
	git -c credential.helper="$PROCESS" credential "$@"
}

inproc () {
	cred real-helper wincred "$@"
}

# Fill, then approve what the fill returned, as an HTTP request does.
fill_approve () {
	cred real-helper "!git-credential-wincred" fill >filled &&
	cred real-helper "!git-credential-wincred" approve <filled &&
	cat filled
}

# Remove all entries for host $1.
clean () {
	printf "protocol=https\nhost=%s\n" "$1" | proc reject
}

# Fill with the input on stdin both ways, and compare output and prompts.
fill_both () {
	cat >fill-input &&
	proc fill <fill-input >expect 2>expect-err &&
	inproc fill <fill-input >actual 2>actual-err &&
	test_cmp expect actual &&
	test_cmp expect-err actual-err
}

test_expect_success WINCRED 'setup Credential Manager tests' '
	install_git real-helper &&
	cp "$HELPER_EXE" real-helper/libexec/git-core/ &&
	for host in one two three four five six
	do
		clean $host.wincred.invalid || return 1
	done
'

test_expect_success WINCRED 'helper spellings run in-process' '
	test_when_finished "clean one.wincred.invalid; rm -f trace" &&
	printf "url=https://s@one.wincred.invalid\npassword=p\n" |
	proc approve &&
	echo url=https://one.wincred.invalid >input &&
	for helper in wincred "!git-credential-wincred" \
		"!git credential-wincred"
	do
		cred real-helper "$helper" fill <input >actual &&
		test_grep "password=p" actual &&
		test_grep "\"label\":\"wincred\"" trace &&
		test_grep ! "wincred/fallback" trace &&
		test_grep ! "\"event\":\"child_start\"" trace &&
		rm trace || return 1
	done
'

test_expect_success WINCRED 'in-process and helper store read each other' '
	test_when_finished "clean one.wincred.invalid" &&
	user=$(printf "j\303\266rg") &&
	pass=$(printf "p\303\244ss") &&
	cat >expect <<-EOF &&
	protocol=https
	host=one.wincred.invalid
	username=$user
	password=$pass
	EOF
	inproc approve <expect &&
	echo url=https://one.wincred.invalid | proc fill >actual &&
	test_cmp expect actual &&

	printf "url=https://u2@one.wincred.invalid\npassword=p2\n" |
	proc approve &&
	echo url=https://u2@one.wincred.invalid | fill_both &&
	test_grep "password=p2" actual
'

test_expect_success WINCRED 'oauth_refresh_token and expiry round trip' '
	test_when_finished "clean four.wincred.invalid" &&
	inproc approve <<-\EOF &&
	url=https://o@four.wincred.invalid
	password=p
	oauth_refresh_token=tok
	password_expiry_utc=9999999999
	EOF
	echo url=https://four.wincred.invalid | fill_both &&
	test_grep "oauth_refresh_token=tok" actual &&
	test_grep "password_expiry_utc=9999999999" actual
'

test_expect_success WINCRED 'wwwauth[] is ignored and a long line fails' '
	test_when_finished "clean five.wincred.invalid; rm -f trace" &&
	printf "url=https://w@five.wincred.invalid\npassword=p\n" |
	proc approve &&
	printf "url=https://five.wincred.invalid\nwwwauth[]=basic realm=x\n" |
	fill_both &&
	test_grep "password=p" actual &&

	long=$(printf "%0102400d" 0 | tr 0 a) &&
	printf "url=https://five.wincred.invalid\nwwwauth[]=%s\n" "$long" |
	inproc fill >actual 2>err &&
	test_grep "wincred/fallback" trace &&
	test_grep "bad input" err &&
	test_grep "password=askpass-password" actual
'

test_expect_success WINCRED 'erase matches the password as the helper does' '
	test_when_finished "clean six.wincred.invalid" &&
	printf "url=https://e@six.wincred.invalid\npassword=right\n" |
	proc approve &&
	printf "url=https://e@six.wincred.invalid\npassword=wrong\n" |
	inproc reject &&
	echo url=https://e@six.wincred.invalid | proc fill >actual &&
	test_grep "password=right" actual &&
	printf "url=https://e@six.wincred.invalid\npassword=right\n" |
	inproc reject &&
	echo url=https://e@six.wincred.invalid | proc fill >actual &&
	test_grep "password=askpass-password" actual
'

test_expect_success WINCRED 'approving what get returned leaves it unchanged' '
	test_when_finished "clean one.wincred.invalid; rm -f trace" &&
	printf "url=https://d@one.wincred.invalid\npassword=p\n" |
	proc approve &&
	echo url=https://one.wincred.invalid | fill_approve >actual &&
	test_grep "password=p" actual &&
	test_grep "wincred/unchanged" trace
'

test_expect_success WINCRED 'pathless get of a path entry stores a new entry' '
	test_when_finished "clean two.wincred.invalid; rm -f trace" &&
	printf "url=https://c@two.wincred.invalid/repo.git\npassword=p\n" |
	git -c credential.useHttpPath=true \
		-c credential.helper="$PROCESS" credential approve &&
	echo url=https://two.wincred.invalid | fill_approve >actual &&
	test_grep "password=p" actual &&
	test_grep ! "wincred/unchanged" trace &&

	echo url=https://two.wincred.invalid/repo.git |
	git -c credential.useHttpPath=true \
		-c credential.helper="$PROCESS" credential reject &&
	echo url=https://two.wincred.invalid | proc fill >actual &&
	test_grep "username=c" actual &&
	test_grep "password=p" actual
'

test_done
