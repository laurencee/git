#!/bin/sh

test_description='check pre-push hooks'
GIT_TEST_DEFAULT_INITIAL_BRANCH_NAME=main
export GIT_TEST_DEFAULT_INITIAL_BRANCH_NAME

. ./test-lib.sh

test_expect_success 'setup' '
	test_hook pre-push <<-\EOF &&
	cat >actual
	EOF

	git config push.default upstream &&
	git init --bare repo1 &&
	git remote add parent1 repo1 &&
	test_commit one &&
	cat >expect <<-EOF &&
	HEAD $(git rev-parse HEAD) refs/heads/foreign $(test_oid zero)
	EOF

	test_when_finished "rm actual" &&
	git push parent1 HEAD:foreign &&
	test_cmp expect actual
'

COMMIT1="$(git rev-parse HEAD)"
export COMMIT1

test_expect_success 'push with failing hook' '
	test_hook pre-push <<-\EOF &&
	cat >actual &&
	exit 1
	EOF

	test_commit two &&
	cat >expect <<-EOF &&
	HEAD $(git rev-parse HEAD) refs/heads/main $(test_oid zero)
	EOF

	test_when_finished "rm actual" &&
	test_must_fail git push parent1 HEAD &&
	test_cmp expect actual
'

test_expect_success '--no-verify bypasses hook' '
	git push --no-verify parent1 HEAD &&
	test_path_is_missing actual
'

COMMIT2="$(git rev-parse HEAD)"
export COMMIT2

test_expect_success 'push with hook' '
	test_hook --setup pre-push <<-\EOF &&
	echo "$1" >actual
	echo "$2" >>actual
	cat >>actual
	EOF

	cat >expect <<-EOF &&
	parent1
	repo1
	refs/heads/main $COMMIT2 refs/heads/foreign $COMMIT1
	EOF

	git push parent1 main:foreign &&
	test_cmp expect actual
'

test_expect_success 'add a branch' '
	git checkout -b other parent1/foreign &&
	test_commit three
'

COMMIT3="$(git rev-parse HEAD)"
export COMMIT3

test_expect_success 'push to default' '
	cat >expect <<-EOF &&
	parent1
	repo1
	refs/heads/other $COMMIT3 refs/heads/foreign $COMMIT2
	EOF
	git push &&
	test_cmp expect actual
'

test_expect_success 'push non-branches' '
	cat >expect <<-EOF &&
	parent1
	repo1
	refs/tags/one $COMMIT1 refs/tags/tag1 $ZERO_OID
	HEAD~ $COMMIT2 refs/heads/prev $ZERO_OID
	EOF

	git push parent1 one:tag1 HEAD~:refs/heads/prev &&
	test_cmp expect actual
'

test_expect_success 'push delete' '
	cat >expect <<-EOF &&
	parent1
	repo1
	(delete) $ZERO_OID refs/heads/prev $COMMIT2
	EOF

	git push parent1 :prev &&
	test_cmp expect actual
'

test_expect_success 'push to URL' '
	cat >expect <<-EOF &&
	repo1
	repo1
	HEAD $COMMIT3 refs/heads/other $ZERO_OID
	EOF

	git push repo1 HEAD &&
	test_cmp expect actual
'

test_expect_success 'set up many-ref tests' '
	{
		nr=1000 &&
		while test $nr -lt 2000
		do
			nr=$(( $nr + 1 )) &&
			echo "create refs/heads/b/$nr $COMMIT3" || return 1
		done
	} | git update-ref --stdin
'

test_expect_success 'sigpipe does not cause pre-push hook failure' '
	test_hook --clobber pre-push <<-\EOF &&
	exit 0
	EOF
	git push parent1 "refs/heads/b/*:refs/heads/b/*"
'

test_expect_success 'can write to stderr' '
	test_hook --clobber pre-push <<-\EOF &&
	echo foo >/dev/stderr &&
	exit 0
	EOF

	test_commit third &&
	echo foo >expect &&
	git push --quiet parent1 HEAD 2>actual &&
	test_cmp expect actual
'

test_expect_success 'push.startHookEarly starts the hook before connecting' '
	test_when_finished "rm -f started actual" &&
	test_hook --clobber pre-push <<-\EOF &&
	>started
	echo "$1" >actual
	echo "$2" >>actual
	cat >>actual
	EOF
	write_script receive-pack-after-hook <<-\EOF &&
	i=0
	while ! test -f started
	do
		i=$((i + 1))
		test $i -le 60 || exit 1
		sleep 1
	done
	exec git-receive-pack "$@"
	EOF

	test_commit early &&
	cat >expect <<-EOF &&
	parent1
	repo1
	refs/heads/main $(git rev-parse main) refs/heads/early $(test_oid zero)
	EOF
	git -c push.startHookEarly=true push \
		--receive-pack="\"$PWD/receive-pack-after-hook\"" \
		parent1 main:early &&
	test_cmp expect actual
'

test_expect_success 'push.startHookEarly respects a failing hook' '
	test_when_finished "rm -f actual" &&
	test_hook --clobber pre-push <<-\EOF &&
	cat >actual
	exit 1
	EOF

	test_must_fail git -c push.startHookEarly=true push parent1 \
		main:refused &&
	test_grep "refs/heads/refused" actual &&
	test_must_fail git -C repo1 rev-parse --verify refs/heads/refused
'

test_expect_success 'push.startHookEarly runs the hook without refs to push' '
	test_when_finished "rm -f actual" &&
	test_hook --clobber pre-push <<-\EOF &&
	cat >actual
	EOF

	git -c push.startHookEarly=true push parent1 main:early &&
	test_must_be_empty actual
'

test_expect_success 'push.startHookEarly accepts a hook that ignores its input' '
	test_hook --clobber pre-push <<-\EOF &&
	exit 0
	EOF

	git -c push.startHookEarly=true push parent1 main:ignored-input &&
	git -C repo1 rev-parse --verify refs/heads/ignored-input
'

test_expect_success 'push.startHookEarly stops the hook if the push fails first' '
	test_when_finished "rm -f finished" &&
	test_hook --clobber pre-push <<-\EOF &&
	read line
	>finished
	EOF

	test_must_fail git -c push.startHookEarly=true push \
		"$PWD/missing" main 2>err &&
	test_must_fail git -c push.startHookEarly=true push parent1 \
		refs/heads/none:early 2>>err &&
	test_grep ! "died of signal" err &&
	test_path_is_missing finished
'

test_expect_success 'push.startHookEarly leaves several hooks to the usual path' '
	test_when_finished "rm -f traditional configured" &&
	test_hook --clobber pre-push <<-\EOF &&
	cat >traditional
	EOF

	test_config hook.other.event pre-push &&
	test_config hook.other.command "cat >configured; :" &&
	git -c push.startHookEarly=true push parent1 main:several &&
	test_grep "refs/heads/several" traditional &&
	test_cmp traditional configured
'

for early in false true
do
	test_expect_success "the hook gets the branches of the remote (early: $early)" '
		test_when_finished "rm -rf branches.git actual branches" &&
		git init --bare branches.git &&
		test_hook --clobber pre-push <<-\EOF &&
		cat >actual
		cp "$GIT_PUSH_REMOTE_BRANCHES" branches
		EOF
		test_config push.startHookEarly $early &&

		git push branches.git main:one &&
		test_must_be_empty branches &&
		git push branches.git main~:one -f &&
		printf "%s\trefs/heads/one\n" $(git rev-parse main) >expect &&
		test_cmp expect branches &&

		git push branches.git main:two &&
		printf "%s\trefs/heads/one\n" $(git rev-parse main~) >expect &&
		test_cmp expect branches &&

		git push branches.git :one &&
		printf "%s\trefs/heads/two\n" $(git rev-parse main) >>expect &&
		test_cmp expect branches &&

		git push branches.git main:two main:three &&
		printf "%s\trefs/heads/two\n" $(git rev-parse main) >expect &&
		test_cmp expect branches &&

		test_must_fail git push branches.git main~:two &&
		ls .git >files &&
		test_grep ! push-remote-branches files
	'
done

test_done
