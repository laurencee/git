#include "git-compat-util.h"
#include "config.h"
#include "gettext.h"
#include "hex.h"
#include "hook.h"
#include "object.h"
#include "odb.h"
#include "pkt-line.h"
#include "receive-hook-pipe.h"
#include "refs.h"
#include "refs/refs-internal.h"
#include "repository.h"
#include "run-command.h"
#include "server-info.h"
#include "sigchain.h"
#include "strbuf.h"
#include "string-list.h"
#include "trace2.h"

#define HOOK_PIPE_ENVIRONMENT "GIT_RECEIVE_HOOK_PIPE"
#define HOOK_PIPE_HOOKS_ENVIRONMENT "GIT_RECEIVE_HOOK_PIPE_HOOKS"
#define HOOK_PIPE_COMMANDS_ENVIRONMENT "GIT_RECEIVE_HOOK_PIPE_COMMANDS"

static struct string_list piped_hooks = STRING_LIST_INIT_DUP;
static int pipe_in = -1, pipe_out = -1;
static int offer_commands;

static int take_over_fd(uintmax_t value)
{
#ifdef GIT_WINDOWS_NATIVE
	HANDLE handle = (HANDLE)(uintptr_t)value;

	if (value > UINTPTR_MAX || GetFileType(handle) != FILE_TYPE_PIPE ||
	    !SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0))
		return -1;
	return _open_osfhandle((intptr_t)handle, O_BINARY | O_NOINHERIT);
#else
	if (value <= STDERR_FILENO || value > INT_MAX ||
	    fcntl((int)value, F_SETFD, FD_CLOEXEC) < 0)
		return -1;
	return (int)value;
#endif
}

void receive_hook_pipe_init(void)
{
	const char *pipes = getenv(HOOK_PIPE_ENVIRONMENT);
	const char *hooks = getenv(HOOK_PIPE_HOOKS_ENVIRONMENT);
	uintmax_t in, out;
	char *end;

	if (!pipes != !hooks)
		die(_("%s and %s must be set together"), HOOK_PIPE_ENVIRONMENT,
		    HOOK_PIPE_HOOKS_ENVIRONMENT);

	if (pipes) {
		in = strtoumax(pipes, &end, 10);
		if (end == pipes || *end != ',')
			die(_("invalid %s"), HOOK_PIPE_ENVIRONMENT);
		pipes = end + 1;
		out = strtoumax(pipes, &end, 10);
		if (end == pipes || *end || in == out)
			die(_("invalid %s"), HOOK_PIPE_ENVIRONMENT);

		pipe_in = take_over_fd(in);
		pipe_out = take_over_fd(out);
		if (pipe_in < 0 || pipe_out < 0)
			die(_("cannot use the pipes in %s"),
			    HOOK_PIPE_ENVIRONMENT);

		string_list_split(&piped_hooks, hooks, " ", -1);
		offer_commands = git_env_bool(HOOK_PIPE_COMMANDS_ENVIRONMENT, 0);
	}

	unsetenv(HOOK_PIPE_ENVIRONMENT);
	unsetenv(HOOK_PIPE_HOOKS_ENVIRONMENT);
	unsetenv(HOOK_PIPE_COMMANDS_ENVIRONMENT);
}

int receive_hook_pipe_handles(struct repository *r, const char *hook_name)
{
	struct string_list *hooks;
	int handles = 1;

	if (!unsorted_string_list_has_string(&piped_hooks, hook_name))
		return 0;

	/* Refs may have been updated before the pipe failed. */
	if (pipe_in < 0 && !strcmp(hook_name, "post-receive"))
		return 0;

	if (!repo_config_get(r, "core.hookspath"))
		return 0;

	hooks = list_hooks(r, hook_name, NULL);
	for (size_t i = 0; i < hooks->nr; i++) {
		struct hook *h = hooks->items[i].util;

		if (h->kind == HOOK_CONFIGURED && !h->u.configured.disabled)
			handles = 0;
	}
	string_list_clear_func(hooks, hook_free);
	free(hooks);

	return handles;
}

int receive_hook_pipe_add(struct strbuf *request, const char *key,
			  const char *value)
{
	if (strlen(key) + 1 + strlen(value) > LARGE_PACKET_DATA_MAX)
		return -1;

	packet_buf_write(request, "%s %s", key, value);
	return 0;
}

enum lookup_result {
	LOOKUP_FOUND,
	LOOKUP_MISSING,
	LOOKUP_FAILED,
};

/* Unlike get_oid(), this does not guess or die, and tells why it failed. */
static enum lookup_result look_up_name(struct repository *r, const char *name,
				       struct object_id *oid)
{
	struct ref_store *refs = get_main_ref_store(r);
	struct strbuf referent = STRBUF_INIT;
	unsigned int type = 0;
	int failure_errno = 0;
	const char *end;
	enum lookup_result ret = LOOKUP_FOUND;

	if (!parse_oid_hex_algop(name, oid, &end, r->hash_algo) && !*end)
		return LOOKUP_FOUND;
	if (!starts_with(name, "refs/") || check_refname_format(name, 0))
		return LOOKUP_FAILED;

	if (refs_read_raw_ref(refs, name, oid, &referent, &type,
			      &failure_errno))
		ret = failure_errno == ENOENT || failure_errno == EISDIR ||
			failure_errno == ENOTDIR ?
			LOOKUP_MISSING : LOOKUP_FAILED;
	else if ((type & REF_ISSYMREF) && refs_read_ref(refs, name, oid))
		ret = LOOKUP_FAILED;

	strbuf_release(&referent);
	return ret;
}

static int send_object(struct repository *r, const char *name,
		       int with_contents)
{
	struct object_id oid;
	enum object_type type;
	size_t size;
	void *contents = NULL;
	struct object_info oi = OBJECT_INFO_INIT;
	enum lookup_result found = look_up_name(r, name, &oid);
	int ret;

	oi.typep = &type;
	oi.sizep = &size;
	if (with_contents)
		oi.contentp = &contents;

	if (found == LOOKUP_FOUND) {
		enum odb_read_status status =
			odb_read_object_info_extended(r->objects, &oid, &oi,
						      0);

		if (status != ODB_READ_OK) {
			contents = NULL;
			found = status == ODB_READ_NOT_FOUND &&
				!starts_with(name, "refs/") ?
				LOOKUP_MISSING : LOOKUP_FAILED;
		}
	}

	if (found != LOOKUP_FOUND)
		ret = packet_write_fmt_gently(pipe_out, "%s",
					      found == LOOKUP_MISSING ?
					      "missing" : "failed");
	else
		ret = packet_write_fmt_gently(pipe_out, "object %s %s %"PRIuMAX,
					      oid_to_hex(&oid), type_name(type),
					      (uintmax_t)size);
	if (!ret && contents)
		ret = write_packetized_from_buf_no_flush(contents, size,
							 pipe_out);

	free(contents);
	return ret;
}

/* Like "git symbolic-ref HEAD <target>", but leaves an unchanged HEAD alone. */
static int set_head(struct repository *r, const char *target)
{
	struct ref_store *refs = get_main_ref_store(r);
	const char *current;

	if (!starts_with(target, "refs/heads/") ||
	    check_refname_format(target, 0))
		return error(_("cannot point HEAD to '%s'"), target);

	current = refs_resolve_ref_unsafe(refs, "HEAD", RESOLVE_REF_NO_RECURSE,
					  NULL, NULL);
	if (current && !strcmp(current, target))
		return 0;
	return refs_update_symref(refs, "HEAD", target, NULL);
}

struct pipe_command {
	struct repository *repo;
	/* What to set HEAD to, or NULL to update the server info. */
	const char *head;
};

static int run_pipe_command(int in UNUSED, int out UNUSED, void *data)
{
	struct pipe_command *command = data;
	struct repository current;
	int ret;

	/* The refs and packs we have cached can miss those of other pushes. */
	if (repo_init(&current, command->repo->gitdir, NULL))
		return error(_("cannot open the repository again"));

	if (command->head)
		ret = set_head(&current, command->head);
	else
		ret = update_server_info(&current, 0);
	repo_clear(&current);
	return ret;
}

/* A command can die, which must not end the push, so run it as "async". */
static int answer_command(struct repository *r, const char *head)
{
	struct pipe_command command = { .repo = r, .head = head };
	struct async async = { .proc = run_pipe_command, .data = &command };
	int failed = start_async(&async) || finish_async(&async);

	return packet_write_fmt_gently(pipe_out, "%s",
				       failed ? "failed" : "done");
}

static enum packet_read_status read_reply(char *line, unsigned int size,
					  int *len)
{
	return packet_read_with_status(pipe_in, NULL, NULL, line, size, len,
				       PACKET_READ_GENTLE_ON_EOF |
				       PACKET_READ_GENTLE_ON_READ_ERROR);
}

static enum receive_hook_pipe_result
receive_answer(struct repository *r, int accept_commands,
	       const struct receive_hook_pipe_output *output)
{
	static char line[LARGE_PACKET_MAX + 1];
	const char *arg;
	enum receive_hook_pipe_result ret;
	int len, first = 1;

	for (;; first = 0) {
		if (read_reply(line, sizeof(line), &len) != PACKET_READ_NORMAL)
			return RECEIVE_HOOK_PIPE_FAILED;

		if (skip_prefix(line, "message ", &arg)) {
			output->message(arg, len - (arg - line));
		} else if (memchr(line, '\0', len)) {
			return RECEIVE_HOOK_PIPE_FAILED;
		} else if (!strcmp(line, "keepalive")) {
			output->keepalive();
		} else if (skip_prefix(line, "info ", &arg)) {
			if (send_object(r, arg, 0))
				return RECEIVE_HOOK_PIPE_FAILED;
		} else if (skip_prefix(line, "contents ", &arg)) {
			if (send_object(r, arg, 1))
				return RECEIVE_HOOK_PIPE_FAILED;
		} else if (accept_commands &&
			   !strcmp(line, "update-server-info")) {
			if (answer_command(r, NULL))
				return RECEIVE_HOOK_PIPE_FAILED;
		} else if (accept_commands &&
			   skip_prefix(line, "set-head ", &arg)) {
			if (answer_command(r, arg))
				return RECEIVE_HOOK_PIPE_FAILED;
		} else {
			break;
		}
	}

	if (!strcmp(line, "ok"))
		ret = RECEIVE_HOOK_PIPE_OK;
	else if (!strcmp(line, "error"))
		ret = RECEIVE_HOOK_PIPE_DECLINED;
	else if (first && !strcmp(line, "fallback"))
		ret = RECEIVE_HOOK_PIPE_FALLBACK;
	else
		return RECEIVE_HOOK_PIPE_FAILED;

	if (read_reply(line, sizeof(line), &len) != PACKET_READ_FLUSH)
		return RECEIVE_HOOK_PIPE_FAILED;
	return ret;
}

enum receive_hook_pipe_result
receive_hook_pipe_run(struct repository *r, const char *hook_name,
		      struct strbuf *request,
		      const struct receive_hook_pipe_output *output)
{
	enum receive_hook_pipe_result ret = RECEIVE_HOOK_PIPE_FAILED;
	int accept_commands = offer_commands &&
		!strcmp(hook_name, "post-receive");

	trace2_region_enter("receive-hook-pipe", hook_name, r);
	sigchain_push(SIGPIPE, SIG_IGN);

	if (accept_commands)
		receive_hook_pipe_add(request, "commands",
				      "update-server-info set-head");
	packet_buf_flush(request);
	if (pipe_in >= 0 &&
	    write_in_full(pipe_out, request->buf, request->len) >= 0)
		ret = receive_answer(r, accept_commands, output);

	if (ret == RECEIVE_HOOK_PIPE_FAILED) {
		error(_("the hook pipe failed during the '%s' hook"),
		      hook_name);
		if (pipe_in >= 0) {
			close(pipe_in);
			close(pipe_out);
			pipe_in = pipe_out = -1;
		}
	}

	sigchain_pop(SIGPIPE);
	trace2_region_leave("receive-hook-pipe", hook_name, r);
	return ret;
}
