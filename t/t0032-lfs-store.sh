#!/bin/sh

test_description='handling of local Git LFS objects without Git LFS'

. ./test-lib.sh
. "$TEST_DIRECTORY/lib-parallel-checkout.sh"

# pointer <file>: print the pointer for the content of the file
pointer () {
	printf "version https://git-lfs.github.com/spec/v1\n" &&
	printf "oid sha256:%s\n" "$(test-tool sha256 <"$1")" &&
	printf "size %s\n" "$(test_file_size "$1")"
}

# object <file>: print the path of the object for the content of the file
object () {
	oid=$(test-tool sha256 <"$1") &&
	echo ".git/lfs/objects/$(echo $oid | cut -c1-2)/$(echo $oid | cut -c3-4)/$oid"
}

# The stand-in for Git LFS only leaves a mark and fails, so a command that
# needs the filter fails too.
expect_filter_needed () {
	rm -f lfs-started &&
	test_must_fail "$@" &&
	test_path_is_file lfs-started
}

expect_filter_unneeded () {
	rm -f lfs-started &&
	"$@" &&
	test_path_is_missing lfs-started
}

test_expect_success 'setup' '
	mkdir bin &&
	write_script bin/git-lfs <<-EOF &&
	printf "%s" "\$GIT_LFS_REPO_INFO" >"$(pwd)/lfs-started"
	{ echo "\${PWD##*/}" && env | grep "^GIT_DIR=\|^GIT_PREFIX="; } >"$(pwd)/lfs-place"
	exit 1
	EOF
	PATH="$PWD/bin:$PATH" &&
	export PATH &&
	git config filter.lfs.process "git-lfs filter-process" &&
	git config filter.lfs.required true &&
	git config filter.lfs.useLfsStore true &&
	git config lfs.repositoryFormatVersion 0 &&
	git config hook.lfs-pre-push.command "git-lfs pre-push" &&
	git config hook.lfs-pre-push.event pre-push &&
	echo "*.bin filter=lfs -text" >.gitattributes &&
	git add .gitattributes &&
	test_commit base &&
	printf "one\r\ntwo\n" >small.bin &&
	test-tool genrandom large 2100000 >large.bin
'

test_expect_success 'add stores objects and writes pointers' '
	for f in small large
	do
		pointer $f.bin >$f.pointer &&
		expect_filter_unneeded git add $f.bin &&
		git cat-file blob :$f.bin >actual &&
		test_cmp $f.pointer actual &&
		test_cmp_bin $f.bin "$(object $f.bin)" || return 1
	done &&
	test_dir_is_empty .git/lfs/tmp
'

test_expect_success 'add uses an object the store already has' '
	cp small.bin same.bin &&
	expect_filter_unneeded git add same.bin &&
	git cat-file blob :same.bin >actual &&
	test_cmp small.pointer actual
'

test_expect_success 'add a file that is too large to keep in memory' '
	test_when_finished "git rm -f --cached huge.bin && rm huge.bin" &&
	test-tool genrandom huge 70000000 >huge.bin &&
	pointer huge.bin >expect &&
	expect_filter_unneeded git add huge.bin &&
	git cat-file blob :huge.bin >actual &&
	test_cmp expect actual &&
	test_cmp_bin huge.bin "$(object huge.bin)"
'

test_expect_success 'checkout reads objects from the store' '
	git commit -m objects &&
	for f in small large
	do
		mv $f.bin $f.orig &&
		expect_filter_unneeded git checkout -- $f.bin &&
		test_cmp_bin $f.orig $f.bin || return 1
	done
'

test_expect_success 'parallel checkout copies objects from the store' '
	set_checkout_config 2 0 &&
	rm small.bin large.bin &&
	expect_filter_unneeded test_checkout_workers 2 \
		git checkout -- small.bin large.bin &&
	test_cmp_bin small.orig small.bin &&
	test_cmp_bin large.orig large.bin &&
	expect_filter_unneeded git diff-index --exit-code HEAD --
'

test_expect_success 'parallel checkout needs Git LFS for objects not in the store' '
	set_checkout_config 2 0 &&
	object=$(object small.bin) &&
	test_when_finished "mv saved $object && git checkout -- small.bin" &&
	rm small.bin &&
	mv "$object" saved &&
	expect_filter_needed git checkout -- small.bin
'

test_expect_success MINGW 'parallel checkout needs Git LFS for objects it cannot read' '
	set_checkout_config 2 0 &&
	object=$(cygpath -w "$(object small.bin)") &&
	test_when_finished "git checkout -- small.bin" &&
	test_when_finished "icacls \"\$object\" //reset" &&
	icacls "$object" //deny "*S-1-1-0:(RD)" &&
	echo changed >small.bin &&
	expect_filter_needed git checkout-index -f -n small.bin
'

test_expect_success 'the size of objects counts for parallel checkout' '
	set_checkout_config 2 4 &&
	rm small.bin same.bin &&
	test_checkout_workers 0 git checkout -- small.bin same.bin &&
	rm small.bin large.bin &&
	test_checkout_workers 2 git checkout -- small.bin large.bin
'

test_expect_success 'status and diff of a modified file' '
	test_when_finished "git checkout -- large.bin" &&
	echo more >>large.bin &&
	expect_filter_unneeded git status --porcelain -uno >actual &&
	echo " M large.bin" >expect &&
	test_cmp expect actual &&

	# Git did not have to read the file to know that its size changed.
	test_path_is_missing "$(object large.bin)" &&

	pointer large.bin >expect &&
	oid=$(git hash-object --no-filters expect) &&
	expect_filter_unneeded git diff --full-index large.bin >actual &&
	test_grep "^index $(git rev-parse :large.bin)\.\.$oid " actual &&
	test_grep "^+$(sed -n 2p expect)" actual &&

	test-tool genrandom other 2100000 >large.bin &&
	expect_filter_unneeded git status --porcelain -uno >actual &&
	echo " M large.bin" >expect &&
	test_cmp expect actual &&

	cp large.orig large.bin &&
	expect_filter_unneeded git status --porcelain -uno >actual &&
	test_must_be_empty actual
'

test_expect_success 'lfs.storage moves the store' '
	echo moved >moved.bin &&
	expect_filter_unneeded git -c lfs.storage=other add moved.bin &&
	path=$(object moved.bin) &&
	test_path_is_missing "$path" &&
	test_path_is_file ".git/other/${path#.git/lfs/}" &&
	expect_filter_unneeded git -c lfs.storage="$(pwd)/abs" add --renormalize moved.bin &&
	test_path_is_file "abs/${path#.git/lfs/}" &&
	git rm -f --cached moved.bin
'

test_expect_success 'checkout needs Git LFS for objects not in the store' '
	object=$(object small.bin) &&
	rm small.bin &&
	mv "$object" saved &&
	expect_filter_needed git checkout -- small.bin &&
	echo truncated >"$object" &&
	expect_filter_needed git checkout -- small.bin &&
	mv saved "$object" &&
	expect_filter_unneeded git checkout -- small.bin
'

test_expect_success 'add needs Git LFS for pointers and empty files' '
	cp small.pointer pointer.bin &&
	expect_filter_needed git add pointer.bin &&
	>empty.bin &&
	expect_filter_needed git add empty.bin
'

test_expect_success 'settings only Git LFS understands' '
	rm small.bin &&
	expect_filter_needed env GIT_LFS_SKIP_SMUDGE=1 \
		git checkout -- small.bin &&
	expect_filter_needed git -c lfs.fetchExclude=x checkout -- small.bin &&
	expect_filter_needed git -c lfs.extension.x.clean=cat \
		checkout -- small.bin &&
	expect_filter_needed \
		git -c filter.lfs.process="git-lfs filter-process --skip" \
		checkout -- small.bin &&
	expect_filter_needed git -c filter.lfs.useLfsStore=false \
		checkout -- small.bin &&
	rm -f lfs-started &&
	git -c filter.lfs.required=false checkout -- small.bin &&
	test_path_is_file lfs-started &&
	rm small.bin
'

test_expect_success '.lfsconfig in the working tree, the index and HEAD' '
	test_when_finished "git reset --soft objects && git reset --hard" &&
	git tag objects &&

	# "git commit" must not have to compare its content again.
	test-tool chmtime =-60 large.bin &&
	git add large.bin &&

	# Git LFS decides what conflict markers and includes mean.
	for content in "<<<<<<< HEAD" "[include]path=other"
	do
		echo "$content" >.lfsconfig &&
		rm -f small.bin &&
		expect_filter_needed git checkout -- small.bin || return 1
	done &&
	rm .lfsconfig &&

	git config -f .lfsconfig lfs.url https://example.com/ &&
	expect_filter_unneeded git checkout -- small.bin &&
	git config -f .lfsconfig lfs.fetchExclude x &&
	rm small.bin &&
	expect_filter_needed git checkout -- small.bin &&
	git add .lfsconfig &&
	rm .lfsconfig &&
	expect_filter_needed git checkout -- small.bin &&
	git commit -m lfsconfig &&
	git rm --cached .lfsconfig &&
	expect_filter_needed git checkout -- small.bin
'

# lfs_repo_info <in-index> <in-HEAD> <expects-download> [<git-option>...]: print
# what Git should tell Git LFS
lfs_repo_info () {
	printf "1\001%s\001%s%s%s\001" "$(git rev-parse --is-bare-repository \
		--git-dir --git-common-dir --show-toplevel)" $1 $2 $3 &&
	shift 3 &&
	git "$@" config --list -z --show-scope | tr "\000" "\001"
}

test_expect_success 'tell the filter about the repository' '
	test_when_finished "git reset --soft objects && git reset --hard" &&
	test_config lfs.multi "one
	two" &&
	git config --add lfs.novalue "" &&
	printf "[lfs]\n\tnovalue\n" >>.git/config &&
	rm small.bin &&
	lfs_repo_info 0 0 1 -c lfs.fetchExclude=x >expect &&
	expect_filter_needed git -c lfs.fetchExclude=x checkout -- small.bin &&
	test_cmp expect lfs-started &&

	test_config lfs.fetchExclude x &&
	git config -f .lfsconfig lfs.url https://example.com/ &&
	git add .lfsconfig &&
	lfs_repo_info 1 0 1 >expect &&
	expect_filter_needed git checkout -- small.bin &&
	test_cmp expect lfs-started &&

	git commit -m lfsconfig &&
	git rm --cached .lfsconfig &&
	lfs_repo_info 0 1 1 >expect &&
	expect_filter_needed git checkout -- small.bin &&
	test_cmp expect lfs-started
'

test_expect_success 'tell the pre-push hook about the repository' '
	test_when_finished "rm -rf remote.git" &&
	git init --bare remote.git &&
	lfs_repo_info 0 0 0 >expect &&
	expect_filter_needed env GIT_TRACE="$PWD/trace" \
		git push remote.git HEAD &&
	test_cmp expect lfs-started &&
	test_grep "GIT_LFS_REPO_INFO=<redacted>" trace &&
	test_grep ! "lfs.repositoryformatversion" trace
'

test_expect_success 'tell a post-commit hook about the repository' '
	test_config hook.lfs-post-commit.command "git-lfs post-commit" &&
	test_config hook.lfs-post-commit.event post-commit &&
	lfs_repo_info 0 0 0 >expect &&
	rm -f lfs-started &&
	git commit --allow-empty -m hook &&
	test_cmp expect lfs-started
'

test_expect_success 'tell "git lfs" about the repository' '
	test_when_finished "rm -rf outside && git worktree remove -f linked" &&
	lfs_repo_info 0 0 0 >expect &&
	expect_filter_needed git lfs env &&
	test_cmp expect lfs-started &&

	git worktree add --no-checkout linked &&
	(cd linked && lfs_repo_info 0 0 0) >expect &&
	expect_filter_needed git -C linked lfs env &&
	test_cmp expect lfs-started &&

	mkdir outside &&
	expect_filter_needed git -C outside lfs env &&
	test_must_be_empty lfs-started
'

test_expect_success 'start "git lfs" with an unchanged directory and environment' '
	test_when_finished "git worktree remove -f linked" &&
	git worktree add --no-checkout linked &&
	echo linked >expect &&
	expect_filter_needed git -C linked lfs env &&
	test_cmp expect lfs-place &&

	echo "${PWD##*/}" >expect &&
	expect_filter_needed git lfs env &&
	test_cmp expect lfs-place &&
	test_config core.worktree "$(pwd)/.." &&
	expect_filter_needed git lfs env &&
	test_cmp expect lfs-place &&
	test_must_be_empty lfs-started &&

	# Git ignores this file without extensions.worktreeConfig.
	git config --unset core.worktree &&
	test_when_finished "rm -f .git/config.worktree" &&
	echo "[broken" >.git/config.worktree &&
	expect_filter_needed git lfs env &&
	test_cmp expect lfs-place &&
	rm .git/config.worktree &&

	# "git sparse-checkout" moves core.worktree to it.
	test_config extensions.worktreeConfig true &&
	git config --worktree core.worktree "$(pwd)/.." &&
	expect_filter_needed git lfs env &&
	test_cmp expect lfs-place &&
	test_must_be_empty lfs-started &&

	rm .git/config.worktree &&
	mv .git moved.git &&
	echo "gitdir: missing" >.git &&
	test_when_finished "rm .git && mv moved.git .git" &&
	expect_filter_needed git lfs env &&
	test_cmp expect lfs-place &&
	test_must_be_empty lfs-started
'

test_expect_success MINGW 'start "git lfs" in a directory that is reached by a link' '
	test_when_finished "cmd //c rmdir link && rm -rf real" &&
	git init real &&
	cmd //c "mklink /J link real" &&
	echo link >expect &&
	expect_filter_needed git -C link lfs env &&
	test_cmp expect lfs-place &&
	git -C real config core.bare true &&
	expect_filter_needed git -C link lfs env &&
	test_cmp expect lfs-place
'

test_expect_success 'tell the filter about a new clone' '
	test_when_finished "rm -rf no-objects clone trace" &&
	git clone --bare . no-objects &&
	expect_filter_needed env GIT_TRACE="$PWD/trace" \
		git -c filter.lfs.process="git-lfs filter-process" \
		-c filter.lfs.required=true -c core.fsmonitor=true \
		clone no-objects clone &&
	tr "\001" "\n" <lfs-started >fields &&
	echo 000 >expect &&
	sed -n 6p fields >actual &&
	test_cmp expect actual &&
	test_grep ! "fsmonitor--daemon start" trace
'

test_expect_success 'do not tell other filters about the repository' '
	rm small.bin &&
	expect_filter_needed \
		git -c filter.lfs.process="git-lfs filter-process --skip" \
		checkout -- small.bin &&
	test_must_be_empty lfs-started
'

test_expect_success 'configuration that the format has no room for' '
	test_config lfs.fetchExclude x &&
	test_config lfs.separator "$(printf "a\001b")" &&
	expect_filter_needed git checkout -- small.bin &&
	test_must_be_empty lfs-started &&
	value=$(test-tool genzeros 12000 | tr "\000" x) &&
	test_config lfs.separator $value &&
	git config --add lfs.separator $value &&
	git config --add lfs.separator $value &&
	expect_filter_needed git checkout -- small.bin &&
	test_must_be_empty lfs-started
'

test_expect_success 'a repository Git LFS has not set up' '
	rm -f small.bin &&
	expect_filter_needed git -c lfs.repositoryFormatVersion=1 \
		checkout -- small.bin &&
	test_unconfig hook.lfs-pre-push.command &&
	test_unconfig hook.lfs-pre-push.event &&
	expect_filter_needed git checkout -- small.bin &&
	test_hook pre-push <<-\EOF &&
	exit 0
	EOF
	expect_filter_unneeded git checkout -- small.bin
'

# configure_lfs <repository>: do there what the setup does here
configure_lfs () {
	git -C "$1" config filter.lfs.process "git-lfs filter-process" &&
	git -C "$1" config filter.lfs.required true &&
	git -C "$1" config filter.lfs.useLfsStore true &&
	git -C "$1" config lfs.repositoryFormatVersion 0 &&
	git -C "$1" config hook.lfs-pre-push.command "git-lfs pre-push" &&
	git -C "$1" config hook.lfs-pre-push.event pre-push
}

test_expect_success PTHREADS 'pull starts Git LFS when a pointer arrives' '
	test_when_finished "rm -rf upstream downstream trace" &&
	git init upstream &&
	configure_lfs upstream &&
	echo "*.bin filter=lfs -text" >upstream/.gitattributes &&
	git -C upstream add .gitattributes &&
	test_commit -C upstream first &&
	git clone upstream downstream &&
	configure_lfs downstream &&

	test_commit -C upstream second &&
	expect_filter_unneeded git -C downstream pull &&

	test_commit -C upstream third first.t &&
	echo object >upstream/object.bin &&
	git -C upstream add object.bin &&
	git -C upstream commit -m object &&
	expect_filter_unneeded git -C downstream fetch &&
	git -C downstream update-ref -d refs/remotes/origin/HEAD &&
	git -C downstream update-ref -d \
		refs/remotes/origin/$(git -C upstream branch --show-current) &&
	git -C downstream gc --prune=now &&

	# A pull that stops before the checkout only started it early.
	echo changed >downstream/first.t &&
	expect_filter_needed git -C downstream pull 2>err &&
	test_grep "would be overwritten" err &&
	tr "\001" "\n" <lfs-started >fields &&
	echo 001 >expect &&
	sed -n 6p fields >actual &&
	test_cmp expect actual
'

test_expect_success PTHREADS 'pull starts Git LFS again for a new .lfsconfig' '
	test_when_finished "rm -rf upstream downstream trace" &&
	git init upstream &&
	configure_lfs upstream &&
	echo "*.bin filter=lfs -text" >upstream/.gitattributes &&
	git -C upstream add .gitattributes &&
	test_commit -C upstream first &&
	git clone upstream downstream &&
	configure_lfs downstream &&

	echo object >upstream/object.bin &&
	git -C upstream add object.bin &&
	git -C upstream commit -m object &&
	expect_filter_needed env GIT_TRACE="$PWD/trace" \
		git -C downstream pull &&
	test_grep "run_command:.*filter-process" trace >starts &&
	test_line_count = 1 starts &&

	git -C downstream reset --hard &&
	echo other >upstream/object.bin &&
	git config -f upstream/.lfsconfig lfs.url https://example.com/ &&
	git -C upstream add object.bin .lfsconfig &&
	git -C upstream commit -m lfsconfig &&
	rm trace &&
	expect_filter_needed env GIT_TRACE="$PWD/trace" \
		git -C downstream pull &&
	test_grep "run_command:.*filter-process" trace >starts &&
	test_line_count = 2 starts
'

test_done
