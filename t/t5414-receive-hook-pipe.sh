#!/bin/sh

test_description='answer the hooks of receive-pack over a pipe'

. ./test-lib.sh

ALL="pre-receive update post-receive"

# Make a repository whose hook files say that they ran, and answers that
# accept everything.
setup_dest () {
	rm -rf dest.git answers &&
	git init --bare dest.git &&
	git -C dest.git config receive.advertisePushOptions true &&
	mkdir answers &&
	for hook in $ALL
	do
		test_hook --setup -C dest.git $hook <<-EOF &&
		echo "$hook file" >&2
		env | grep GIT_RECEIVE_HOOK_PIPE >&2
		exit 0
		EOF
		test_write_lines ok flush >answers/$hook || return 1
	done
}

# Let the test server answer the given hooks for pushes to "dest".
pipe_hooks () {
	setup_dest &&
	write_script receive-pack <<-EOF
	exec test-tool receive-hook-pipe "$TRASH_DIRECTORY/answers" \
		"$1" git-receive-pack "\$@"
	EOF
}

no_refs () {
	git -C dest.git for-each-ref >refs &&
	test_must_be_empty refs &&
	echo "tmp_objdir-incoming-*" >expect.incoming &&
	(cd dest.git/objects && echo tmp_objdir-incoming-*) >actual.incoming &&
	test_cmp expect.incoming actual.incoming
}

test_expect_success 'setup' '
	test_commit one &&
	oid=$(git rev-parse HEAD) &&
	git config remote.dest.url dest.git &&
	git config remote.dest.receivepack "\"$TRASH_DIRECTORY/receive-pack\""
'

test_expect_success 'the server answers instead of the hook files' '
	pipe_hooks "$ALL" &&
	test_write_lines "message from the server" keepalive ok flush \
		>answers/pre-receive &&
	git push -o first=1 -o "second one" dest HEAD:refs/heads/new 2>err &&
	test_cmp_rev HEAD "$(git -C dest.git rev-parse refs/heads/new)" &&
	test_grep "remote: from the server" err &&
	test_grep ! "file" err &&

	cat >expect <<-EOF &&
	hook pre-receive
	env GIT_PUSH_OPTION_0=first=1
	env GIT_PUSH_OPTION_1=second one
	env GIT_PUSH_OPTION_COUNT=2
	ref $ZERO_OID $oid refs/heads/new
	hook update
	ref $ZERO_OID $oid refs/heads/new
	hook post-receive
	env GIT_PUSH_OPTION_0=first=1
	env GIT_PUSH_OPTION_1=second one
	env GIT_PUSH_OPTION_COUNT=2
	ref $ZERO_OID $oid refs/heads/new
	EOF
	grep "^env GIT_QUARANTINE_PATH=" answers/log &&
	grep "^hook\|^ref\|^env GIT_PUSH" answers/log >actual &&
	test_cmp expect actual
'

test_expect_success 'pre-receive declines the push' '
	pipe_hooks "$ALL" &&
	test_write_lines "message no" error flush >answers/pre-receive &&
	test_must_fail git push dest HEAD:refs/heads/new 2>err &&
	test_grep "remote: no" err &&
	test_grep "pre-receive hook declined" err &&
	no_refs
'

test_expect_success 'update declines the push' '
	pipe_hooks "$ALL" &&
	test_write_lines error flush >answers/update &&
	test_must_fail git push dest HEAD:refs/heads/new 2>err &&
	test_grep "hook declined" err &&
	no_refs
'

test_expect_success 'the server leaves a hook to its file' '
	pipe_hooks "$ALL" &&
	test_write_lines fallback flush >answers/pre-receive &&
	git push dest HEAD:refs/heads/new 2>err &&
	test_grep "pre-receive file" err &&
	test_grep ! "update file" err &&
	test_grep ! "GIT_RECEIVE_HOOK_PIPE" err &&
	grep "^hook post-receive" answers/log
'

test_expect_success 'hooks that are not listed run their files' '
	pipe_hooks "pre-receive" &&
	git push dest HEAD:refs/heads/new 2>err &&
	test_grep ! "pre-receive file" err &&
	test_grep "update file" err &&
	test_grep "post-receive file" err
'

test_expect_success 'configured hooks are not left out' '
	pipe_hooks "$ALL" &&
	git -C dest.git config hook.mine.event pre-receive &&
	git -C dest.git config hook.mine.command "echo configured >&2" &&
	git push dest HEAD:refs/heads/new 2>err &&
	test_grep "configured" err &&
	test_grep "pre-receive file" err &&
	test_grep ! "update file" err
'

test_expect_success 'core.hooksPath is not left out' '
	pipe_hooks "$ALL" &&
	git -C dest.git config core.hooksPath hooks &&
	git push dest HEAD:refs/heads/new 2>err &&
	test_grep "pre-receive file" err &&
	test_grep "update file" err &&
	test_grep "post-receive file" err &&
	test_must_be_empty answers/log
'

while read name answer
do
	test_expect_success "invalid answer declines the push: $name" '
		pipe_hooks "$ALL" &&
		test_write_lines $answer >answers/pre-receive &&
		test_must_fail git push dest HEAD:refs/heads/new 2>err &&
		test_grep "hook pipe failed" err &&
		test_grep "pre-receive hook declined" err &&
		no_refs
	'
done <<\EOF
closed close
empty flush
unknown maybe flush
unfinished ok ok
late-fallback keepalive fallback flush
EOF

test_expect_success 'invalid answer declines the push: not a packet' '
	pipe_hooks "$ALL" &&
	echo "raw zzzz" >answers/pre-receive &&
	test_must_fail git push dest HEAD:refs/heads/new 2>err &&
	test_grep "pre-receive hook declined" err &&
	no_refs
'

test_expect_success 'invalid answer declines the push: ok with a NUL' '
	pipe_hooks "$ALL" &&
	printf "raw 000aok\\0not\nflush\n" >answers/pre-receive &&
	test_must_fail git push dest HEAD:refs/heads/new 2>err &&
	test_grep "hook pipe failed" err &&
	test_grep "pre-receive hook declined" err &&
	no_refs
'

test_expect_success 'messages are passed on as they are' '
	pipe_hooks "$ALL" &&
	test_write_lines "message one, " "message two" error flush \
		>answers/pre-receive &&
	test_must_fail git push dest HEAD:refs/heads/new 2>err &&
	test_grep "remote: one, two" err
'

test_expect_success 'post-receive runs its file if the pipe failed earlier' '
	pipe_hooks "$ALL" &&
	cat >answers/update <<-\EOF &&
	ok
	flush
	close
	EOF
	test_must_fail git push dest \
		HEAD:refs/heads/new HEAD:refs/heads/other 2>err &&
	test_grep "post-receive file" err &&
	test_cmp_rev HEAD "$(git -C dest.git rev-parse refs/heads/new)" &&
	test_must_fail git -C dest.git rev-parse --verify refs/heads/other
'

test_expect_success 'a pipe closed after the update does not undo it' '
	pipe_hooks "$ALL" &&
	echo close >answers/post-receive &&
	git push dest HEAD:refs/heads/new 2>err &&
	test_cmp_rev HEAD "$(git -C dest.git rev-parse refs/heads/new)"
'

test_expect_success 'the server reads objects while it answers' '
	pipe_hooks "$ALL" &&
	size=$(git cat-file -s HEAD) &&
	blob=$(git rev-parse HEAD:one.t) &&
	empty=$(git hash-object -t tree /dev/null) &&
	absent=$(echo $ZERO_OID | tr 0 1) &&
	test_write_lines "ask info refs/heads/new" "ask info $oid" \
		"ask contents $blob" "ask contents $empty" \
		"ask contents $absent" ok flush >answers/pre-receive &&
	cp answers/pre-receive answers/post-receive &&
	git push dest HEAD:refs/heads/new 2>err &&
	cat >expect <<-EOF &&
	answer missing
	answer object $oid commit $size
	answer object $blob blob 4
	one
	answer object $empty tree 0
	answer missing
	answer object $oid commit $size
	answer object $oid commit $size
	answer object $blob blob 4
	one
	answer object $empty tree 0
	answer missing
	EOF
	grep "^answer\|^one" answers/log >actual &&
	test_cmp expect actual
'

test_expect_success 'the server sees what other pushes did meanwhile' '
	pipe_hooks "post-receive" &&
	git -C dest.git config receive.unpackLimit 1 &&
	first=$(git commit-tree -m first -p HEAD HEAD^{tree}) &&
	second=$(git commit-tree -m second -p $first HEAD^{tree}) &&
	first_size=$(git cat-file -s $first) &&
	second_size=$(git cat-file -s $second) &&
	cat >answers/post-receive <<-EOF &&
	ask info refs/heads/other
	ask info $first
	run git push ./dest.git $first:refs/heads/other
	ask info refs/heads/other
	ask contents $first
	run git push ./dest.git $second:refs/heads/other
	ask info refs/heads/other
	ask contents refs/heads/other
	run git -C dest.git pack-refs --all
	ask info refs/heads/other
	run git -C dest.git repack -a -d
	ask contents $second
	run git push ./dest.git :refs/heads/other
	ask info refs/heads/other
	ok
	flush
	EOF
	git push dest HEAD:refs/heads/new &&
	cat >expect <<-EOF &&
	answer missing
	answer missing
	answer object $first commit $first_size
	answer object $first commit $first_size
	answer object $second commit $second_size
	answer object $second commit $second_size
	answer object $second commit $second_size
	answer object $second commit $second_size
	answer missing
	EOF
	grep "^answer" answers/log >actual &&
	test_cmp expect actual
'

test_expect_success 'a failed lookup is not taken for a missing object' '
	pipe_hooks "$ALL" &&
	git -C dest.git config receive.hideRefs refs/hidden &&
	mkdir dest.git/refs/hidden &&
	echo "ref: refs/heads/none" >dest.git/refs/hidden/dangling &&
	echo $ZERO_OID | tr 0 1 >dest.git/refs/hidden/no-object &&
	echo garbage >dest.git/refs/hidden/broken &&
	test_write_lines "ask info refs/hidden/dangling" \
		"ask contents refs/hidden/no-object" \
		"ask info refs/hidden/broken" "ask info heads/new" \
		"ask info HEAD" \
		"ask info $oid^{tree}" "ask info refs/heads/new@{9}" \
		"ask info refs/heads/none" "ask info refs/heads" ok flush \
		>answers/post-receive &&
	git push dest HEAD:refs/heads/new 2>err &&
	test_write_lines failed failed failed failed failed failed failed \
		missing missing | sed "s/^/answer /" >expect &&
	grep "^answer" answers/log >actual &&
	test_cmp expect actual
'

test_expect_success 'invalid pipes stop the push' '
	setup_dest &&
	test_must_fail env GIT_RECEIVE_HOOK_PIPE=none \
		GIT_RECEIVE_HOOK_PIPE_HOOKS="$ALL" \
		git push dest.git HEAD:refs/heads/new 2>err &&
	test_grep "invalid GIT_RECEIVE_HOOK_PIPE" err &&
	test_must_fail env GIT_RECEIVE_HOOK_PIPE_HOOKS="$ALL" \
		git push dest.git HEAD:refs/heads/new 2>err &&
	test_grep "must be set together" err &&
	no_refs
'

test_expect_success 'commands are only offered to a server that asks for them' '
	pipe_hooks "$ALL" &&
	test_write_lines update-server-info ok flush \
		>answers/post-receive &&
	git push dest HEAD:refs/heads/plain 2>err &&
	test_grep ! "^commands" answers/log &&
	test_grep "pipe failed during the .post-receive. hook" err &&
	test_path_is_missing dest.git/info/refs
'

test_expect_success 'commands are only offered for post-receive' '
	pipe_hooks "$ALL" &&
	GIT_RECEIVE_HOOK_PIPE_COMMANDS=1 git push dest HEAD:refs/heads/new &&
	cat >expect <<-EOF &&
	hook pre-receive
	hook update
	hook post-receive
	commands update-server-info set-head
	EOF
	grep "^hook\|^commands" answers/log >actual &&
	test_cmp expect actual &&

	pipe_hooks "$ALL" &&
	test_write_lines "set-head refs/heads/new" ok flush \
		>answers/pre-receive &&
	test_must_fail env GIT_RECEIVE_HOOK_PIPE_COMMANDS=1 \
		git push dest HEAD:refs/heads/new &&
	no_refs
'

test_expect_success 'post-receive updates the server info' '
	pipe_hooks "$ALL" &&
	test_write_lines "ask update-server-info" ok flush \
		>answers/post-receive &&
	GIT_RECEIVE_HOOK_PIPE_COMMANDS=1 \
		git push dest HEAD:refs/heads/new HEAD:refs/heads/other &&
	test_grep "^answer done" answers/log &&
	cp dest.git/info/refs actual.refs &&
	cp dest.git/objects/info/packs actual.packs &&
	git -C dest.git update-server-info --force &&
	test_cmp dest.git/info/refs actual.refs &&
	test_cmp dest.git/objects/info/packs actual.packs &&
	test_grep refs/heads/other actual.refs
'

test_expect_success 'server info has what another push added meanwhile' '
	pipe_hooks "post-receive" &&
	git -C dest.git config receive.unpackLimit 1 &&
	test_when_finished "git update-ref -d refs/heads/other" &&
	git update-ref refs/heads/other \
		$(git commit-tree -m other -p HEAD HEAD^{tree}) &&
	cat >answers/post-receive <<-\EOF &&
	ask update-server-info
	run git push ./dest.git other
	ask update-server-info
	ok
	flush
	EOF
	GIT_RECEIVE_HOOK_PIPE_COMMANDS=1 git push dest HEAD:refs/heads/new &&
	grep "^answer" answers/log >actual &&
	test_write_lines "answer done" "answer done" >expect &&
	test_cmp expect actual &&

	cp dest.git/info/refs refs &&
	sort dest.git/objects/info/packs >packs &&
	git -C dest.git update-server-info --force &&
	test_line_count = 2 dest.git/info/refs &&
	test_cmp dest.git/info/refs refs &&
	sort dest.git/objects/info/packs >expect &&
	test_cmp expect packs
'

test_expect_success 'post-receive sets HEAD like git symbolic-ref' '
	pipe_hooks "$ALL" &&
	git -C dest.git config core.logAllRefUpdates always &&
	git -C dest.git symbolic-ref HEAD refs/heads/old &&
	test_write_lines "ask set-head refs/heads/new" \
		"ask set-head refs/heads/new" ok flush >answers/post-receive &&
	test_hook --setup -C dest.git reference-transaction <<-\EOF &&
	sed "s/^/$1 /" >>transactions
	EOF
	GIT_RECEIVE_HOOK_PIPE_COMMANDS=1 git push dest HEAD:refs/heads/new &&
	test "$(git -C dest.git symbolic-ref HEAD)" = refs/heads/new &&
	test "$(grep -c "^answer done" answers/log)" = 2 &&
	grep HEAD dest.git/transactions >actual &&
	git -C dest.git reflog HEAD >reflog.actual &&

	pipe_hooks "$ALL" &&
	git -C dest.git config core.logAllRefUpdates always &&
	git -C dest.git symbolic-ref HEAD refs/heads/old &&
	test_hook --setup -C dest.git reference-transaction <<-\EOF &&
	sed "s/^/$1 /" >>transactions
	EOF
	git push dest HEAD:refs/heads/new &&
	git -C dest.git symbolic-ref HEAD refs/heads/new &&
	git -C dest.git symbolic-ref HEAD refs/heads/new &&
	grep HEAD dest.git/transactions >expect &&
	git -C dest.git reflog HEAD >reflog.expect &&
	test_cmp expect actual &&
	test_cmp reflog.expect reflog.actual
'

test_expect_success 'a command that fails does not end post-receive' '
	pipe_hooks "$ALL" &&
	head=$(git -C dest.git symbolic-ref HEAD) &&
	test_hook --setup -C dest.git reference-transaction <<-\EOF &&
	! grep HEAD >/dev/null || exit 1
	EOF
	test_write_lines "ask set-head refs/heads/new" \
		"ask set-head refs/tags/one" "ask set-head refs/heads/a..b" \
		"ask set-head HEAD" "ask update-server-info" \
		"message still here" ok flush >answers/post-receive &&
	GIT_RECEIVE_HOOK_PIPE_COMMANDS=1 \
		git push dest HEAD:refs/heads/new 2>err &&
	test_write_lines "answer failed" "answer failed" "answer failed" \
		"answer failed" "answer done" >expect &&
	grep "^answer" answers/log >actual &&
	test_cmp expect actual &&
	test_grep "remote: still here" err &&
	test "$(git -C dest.git symbolic-ref HEAD)" = "$head"
'

test_done
