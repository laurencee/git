#include "git-compat-util.h"
#include "commit.h"
#include "config.h"
#include "gettext.h"
#include "hex.h"
#include "odb.h"
#include "oid-array.h"
#include "oidset.h"
#include "parse.h"
#include "refs.h"
#include "run-command.h"
#include "shallow.h"
#include "sigchain.h"
#include "connected.h"
#include "transport.h"
#include "tree-verify.h"
#include "packfile.h"
#include "promisor-remote.h"

static int promised_object_cb(const struct object_id *oid UNUSED,
			      struct object_info *oi UNUSED,
			      void *payload)
{
	bool *found = payload;
	*found = true;
	return 1;
}

/*
 * For partial clones, we don't want to have to do a regular connectivity check
 * because we have to enumerate and exclude all promisor objects (slow), and
 * then the connectivity check itself becomes a no-op because in a partial
 * clone every object is a promisor object. Instead, just make sure we
 * received, in a promisor packfile, the objects pointed to by each wanted ref.
 *
 * Before checking for promisor packs, be sure we have the latest pack-files
 * loaded into memory.
 *
 * Returns 1 when all object IDs have been found in promisor packs, in which
 * case we're fully connected and thus done. Returns 0 when we have found
 * objects in non-promisor packs, in which case we'll have to fall back to the
 * rev-list-based connectivity checks. Returns a negative error code on error.
 */
static int check_connected_promisor(struct repository *repo,
				    oid_iterate_fn fn,
				    void *cb_data,
				    const struct object_id **oid)
{
	struct odb_for_each_object_options opts = {
		.flags = ODB_FOR_EACH_OBJECT_PROMISOR_ONLY,
		.prefix_hex_len = repo->hash_algo->hexsz,
	};
	int err;

	odb_reprepare(repo->objects);
	do {
		bool found = false;

		opts.prefix = *oid;

		err = odb_for_each_object_ext(repo->objects, NULL,
					      promised_object_cb, &found, &opts);
		if (err < 0)
			return err;

		/*
		 * We have found an object that is not part of a promisor pack,
		 * and thus we cannot skip the full connectivity check.
		 */
		if (!found)
			return 0;
	} while ((*oid = fn(cb_data)) != NULL);

	return 1;
}

/*
 * Fills in the --connectivity-check mode to pass to rev-list.
 */
static void connectivity_check_mode(struct repository *repo,
				    struct check_connected_options *opt,
				    struct strbuf *mode)
{
	const char *algorithm = NULL, *cutoff;
	unsigned long max_commits;

	/*
	 * Deepening fetches do not have the usual boundary of
	 * existing references, so use the full check for them.
	 */
	if (opt->is_deepening_fetch) {
		strbuf_addstr(mode, "full");
		return;
	}

	if (repo_config_get_string_tmp(repo,
				       "transfer.connectivitycheck",
				       &algorithm))
		algorithm = "full";
	if (!strcasecmp(algorithm, "full"))
		strbuf_addstr(mode, "full");
	else if (!strcasecmp(algorithm, "incremental"))
		strbuf_addstr(mode, "incremental");
	else if (!strcasecmp(algorithm, "auto"))
		strbuf_addstr(mode, "auto");
	else if (skip_iprefix(algorithm, "auto=", &cutoff) &&
		 git_parse_ulong(cutoff, &max_commits))
		strbuf_addf(mode, "auto=%lu", max_commits);
	else {
		warning(_("unknown transfer.connectivityCheck algorithm '%s', "
			  "using 'full'"), algorithm);
		strbuf_addstr(mode, "full");
	}
}

/* With more commits than this, the start of rev-list does not matter. */
#define IN_PROCESS_MAX_COMMITS 1000

/*
 * Returns how many incoming commits may be checked without rev-list, or 0 if
 * this process must not do the check.
 */
static unsigned long in_process_max_commits(struct repository *repo,
					    struct check_connected_options *opt,
					    const char *mode)
{
	unsigned long max_commits = IN_PROCESS_MAX_COMMITS;
	const char *cutoff;

	if (!strcmp(mode, "full") || opt->shallow_file ||
	    is_repository_shallow(repo) || repo_has_promisor_remote(repo))
		return 0;
	if (skip_prefix(mode, "auto=", &cutoff))
		max_commits = strtoul(cutoff, NULL, 10);
	return max_commits < IN_PROCESS_MAX_COMMITS ?
		max_commits : IN_PROCESS_MAX_COMMITS;
}

static int add_connected_ref(const struct reference *ref, void *refs)
{
	/* rev-list ignores replacements here, but this process does not. */
	if (starts_with(ref->name, ref_namespace[NAMESPACE_REPLACE].ref))
		return 1;
	oidset_insert(refs, ref->oid);
	return 0;
}

/* Unlike repo_parse_commit_gently(), this does not die on a corrupt object. */
static int read_commit(struct repository *repo, struct commit *commit)
{
	struct object_info oi = OBJECT_INFO_INIT;
	enum object_type type;
	size_t size;
	void *buf;
	int ret = -1;

	oi.typep = &type;
	oi.sizep = &size;
	oi.contentp = &buf;
	if (odb_read_object_info_extended(repo->objects, &commit->object.oid,
					  &oi, OBJECT_INFO_SKIP_FETCH_OBJECT))
		return -1;
	if (type == OBJ_COMMIT)
		ret = parse_commit_buffer(repo, commit, buf, size, 1);
	free(buf);
	return ret;
}

/*
 * Check the usual small update without starting rev-list: walk from the tips
 * to commits that our refs point at, and verify the trees on the way.
 *
 * Returns 1 only if everything is connected. Returns 0 if something is missing
 * or if this simple walk cannot tell, for example because a new branch starts
 * at an older commit. The caller then has to run rev-list.
 */
static int small_update_is_connected(struct repository *repo,
				     const struct oid_array *tips,
				     unsigned long max_commits)
{
	struct oidset refs = OIDSET_INIT;
	struct commit_list *todo = NULL, *incoming = NULL;
	struct oidset seen = OIDSET_INIT;
	unsigned long nr = 0;
	int ret = 0;

	if (refs_for_each_ref(get_main_ref_store(repo), add_connected_ref,
			      &refs) || !oidset_size(&refs))
		goto out;

	for (size_t i = 0; i < tips->nr; i++) {
		struct commit *commit;

		if (odb_read_object_info(repo->objects, &tips->oid[i],
					 NULL) != OBJ_COMMIT)
			goto out;
		commit = lookup_commit(repo, &tips->oid[i]);
		if (!commit)
			goto out;
		if (!oidset_insert(&seen, &tips->oid[i]))
			commit_list_insert(commit, &todo);
	}

	while (todo) {
		struct commit *commit = pop_commit(&todo);

		if (read_commit(repo, commit))
			goto out;
		if (oidset_contains(&refs, &commit->object.oid))
			continue;
		if (++nr > max_commits)
			goto out;

		commit_list_insert(commit, &incoming);
		for (struct commit_list *p = commit->parents; p; p = p->next)
			if (!oidset_insert(&seen, &p->item->object.oid))
				commit_list_insert(p->item, &todo);
	}

	ret = !verify_commits_incremental(repo, &incoming, 0);

out:
	commit_list_free(incoming);
	commit_list_free(todo);
	oidset_clear(&seen);
	oidset_clear(&refs);
	return ret;
}

/* rev-list checks again, and reports what is wrong to the right place. */
static void ignore_error(const char *err UNUSED, va_list params UNUSED)
{
}

struct tip_iterator {
	struct oid_array tips;
	size_t next;
};

static const struct object_id *iterate_tips(void *cb_data)
{
	struct tip_iterator *iter = cb_data;

	return iter->next < iter->tips.nr ? &iter->tips.oid[iter->next++] : NULL;
}

/*
 * If we feed all the commits we want to verify to this command
 *
 *  $ git rev-list --objects --stdin --not --all
 *
 * and if it does not error out, that means everything reachable from
 * these commits locally exists and is connected to our existing refs.
 * Note that this does _not_ validate the individual objects.
 *
 * Returns 0 if everything is connected, non-zero otherwise.
 */
int check_connected(struct repository *repo,
		    oid_iterate_fn fn, void *cb_data,
		    struct check_connected_options *opt)
{
	struct child_process rev_list = CHILD_PROCESS_INIT;
	FILE *rev_list_in;
	struct check_connected_options defaults = CHECK_CONNECTED_INIT;
	struct strbuf mode = STRBUF_INIT;
	const struct object_id *oid;
	int err = 0;
	struct packed_git *new_pack = NULL;
	struct transport *transport;
	struct tip_iterator iter = { .tips = OID_ARRAY_INIT };
	unsigned long max_commits;
	size_t base_len;

	if (!opt)
		opt = &defaults;
	transport = opt->transport;

	oid = fn(cb_data);
	if (!oid) {
		if (opt->err_fd)
			close(opt->err_fd);
		return err;
	}

	if (repo_has_promisor_remote(repo)) {
		err = check_connected_promisor(repo, fn, cb_data, &oid);
		if (err) {
			if (opt->err_fd)
				close(opt->err_fd);
			if (err > 0)
				err = 0;
			return err;
		}
	}

	if (transport && transport->smart_options &&
	    transport->smart_options->self_contained_and_connected &&
	    transport->pack_lockfiles.nr == 1 &&
	    strip_suffix(transport->pack_lockfiles.items[0].string,
			 ".keep", &base_len)) {
		struct strbuf idx_file = STRBUF_INIT;
		strbuf_add(&idx_file, transport->pack_lockfiles.items[0].string,
			   base_len);
		strbuf_addstr(&idx_file, ".idx");
		new_pack = add_packed_git(repo, idx_file.buf,
					  idx_file.len, 1);
		strbuf_release(&idx_file);
	}

	/*
	 * If index-pack already checked that:
	 * - there are no dangling pointers in the new pack
	 * - the pack is self contained
	 * Then if the updated ref is in the new pack, then we
	 * are sure the ref is good and need no rev-list for it.
	 */
	while (new_pack && oid && find_pack_entry_one(oid, new_pack))
		oid = fn(cb_data);
	if (!oid) {
		if (opt->err_fd)
			close(opt->err_fd);
		goto done;
	}

	connectivity_check_mode(repo, opt, &mode);
	max_commits = in_process_max_commits(repo, opt, mode.buf);
	if (max_commits) {
		report_fn old_error_routine = get_error_routine();
		int connected;

		do {
			oid_array_append(&iter.tips, oid);
		} while ((oid = fn(cb_data)) != NULL);

		set_error_routine(ignore_error);
		connected = small_update_is_connected(repo, &iter.tips,
						      max_commits);
		set_error_routine(old_error_routine);

		if (connected) {
			if (opt->err_fd)
				close(opt->err_fd);
			goto done;
		}

		fn = iterate_tips;
		cb_data = &iter;
		oid = fn(cb_data);
	}

	if (opt->shallow_file) {
		strvec_push(&rev_list.args, "--shallow-file");
		strvec_push(&rev_list.args, opt->shallow_file);
	}
	strvec_push(&rev_list.args,"rev-list");
	strvec_push(&rev_list.args, "--objects");
	strvec_push(&rev_list.args, "--stdin");
	if (repo_has_promisor_remote(repo))
		strvec_push(&rev_list.args, "--exclude-promisor-objects");

	/* define where the traversal should stop */
	strvec_push(&rev_list.args, "--not");
	if (!opt->is_deepening_fetch) {
		if (opt->exclude_hidden_refs_section)
			strvec_pushf(&rev_list.args, "--exclude-hidden=%s",
				     opt->exclude_hidden_refs_section);
		strvec_push(&rev_list.args, "--all");
	}
	strvec_push(&rev_list.args, "--alternate-refs");
	strvec_push(&rev_list.args, "--quiet");
	if (opt->progress)
		strvec_pushf(&rev_list.args, "--progress=%s",
			     _("Checking connectivity"));
	strvec_pushf(&rev_list.args, "--connectivity-check=%s", mode.buf);
	strbuf_release(&mode);

	rev_list.git_cmd = 1;
	if (opt->env)
		strvec_pushv(&rev_list.env, opt->env);
	rev_list.in = -1;
	rev_list.no_stdout = 1;
	if (opt->err_fd)
		rev_list.err = opt->err_fd;
	else
		rev_list.no_stderr = opt->quiet;

	if (start_command(&rev_list)) {
		err = error(_("Could not run 'git rev-list'"));
		goto done;
	}

	sigchain_push(SIGPIPE, SIG_IGN);

	rev_list_in = xfdopen(rev_list.in, "w");

	do {
		if (new_pack && find_pack_entry_one(oid, new_pack))
			continue;

		if (fprintf(rev_list_in, "%s\n", oid_to_hex(oid)) < 0)
			break;
	} while ((oid = fn(cb_data)) != NULL);

	if (ferror(rev_list_in) || fflush(rev_list_in)) {
		if (errno != EPIPE && errno != EINVAL)
			error_errno(_("failed write to rev-list"));
		err = -1;
	}

	if (fclose(rev_list_in))
		err = error_errno(_("failed to close rev-list's stdin"));

	sigchain_pop(SIGPIPE);
	err = finish_command(&rev_list) || err;

done:
	oid_array_clear(&iter.tips);
	strbuf_release(&mode);
	if (new_pack) {
		close_pack(new_pack);
		free(new_pack);
	}
	return err;
}
