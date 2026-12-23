#include "test-tool.h"
#include "pkt-line.h"
#include "run-command.h"
#include "sigchain.h"
#include "strbuf.h"

/*
 * Stands in for a server that answers the hooks of git-receive-pack(1) over
 * a pipe. The answer to each hook is in the file <dir>/<hook>, one command a
 * line:
 *
 *	flush		send a flush packet
 *	close		close the pipes
 *	raw <data>	send data that is not a packet, which can contain NULs
 *	ask <line>	send a packet, and log the answer
 *	run <command>	run a shell command
 *	<line>		send a packet
 *
 * Requests are logged in <dir>/log.
 */
static const char usage_msg[] =
	"test-tool receive-hook-pipe <dir> <hooks> <command> [<arg>...]";

static FILE *requests, *replies, *log_file;

static void log_answer(int with_contents)
{
	char line[LARGE_PACKET_MAX + 1];
	const char *size;
	uintmax_t left;

	if (packet_read(fileno(requests), line, sizeof(line), 0) <= 0)
		die("no answer");
	fprintf(log_file, "answer %s\n", line);

	size = strrchr(line, ' ');
	if (!size || !with_contents)
		return;
	for (left = strtoumax(size, NULL, 10); left; ) {
		int len = packet_read(fileno(requests), line, sizeof(line), 0);

		if (len <= 0 || (uintmax_t)len > left)
			die("bad contents");
		fwrite(line, 1, len, log_file);
		left -= len;
	}
}

static int answer(const char *dir, const char *hook)
{
	struct strbuf line = STRBUF_INIT;
	char *path = xstrfmt("%s/%s", dir, hook);
	FILE *script = xfopen(path, "r");
	int fd = fileno(replies), open = 1;
	const char *arg;

	while (open && strbuf_getline(&line, script) != EOF) {
		if (!strcmp(line.buf, "flush")) {
			packet_flush_gently(fd);
		} else if (!strcmp(line.buf, "close")) {
			open = 0;
		} else if (skip_prefix(line.buf, "raw ", &arg)) {
			write_in_full(fd, arg, line.buf + line.len - arg);
		} else if (skip_prefix(line.buf, "run ", &arg)) {
			struct child_process cp = CHILD_PROCESS_INIT;

			cp.use_shell = 1;
			strvec_push(&cp.args, arg);
			strvec_pushl(&cp.env, "GIT_RECEIVE_HOOK_PIPE",
				     "GIT_RECEIVE_HOOK_PIPE_HOOKS", NULL);
			if (run_command(&cp))
				die("'%s' failed", arg);
		} else if (skip_prefix(line.buf, "ask ", &arg)) {
			packet_write_fmt_gently(fd, "%s", arg);
			log_answer(starts_with(arg, "contents "));
		} else {
			packet_write_fmt_gently(fd, "%s", line.buf);
		}
	}

	fclose(script);
	strbuf_release(&line);
	free(path);
	return open;
}

static void serve(const char *dir)
{
	char line[LARGE_PACKET_MAX + 1];
	char *hook = NULL;
	const char *arg;
	enum packet_read_status status;
	int len;

	while ((status = packet_read_with_status(fileno(requests), NULL, NULL,
						 line, sizeof(line), &len,
						 PACKET_READ_GENTLE_ON_EOF)) !=
	       PACKET_READ_EOF) {
		if (status == PACKET_READ_NORMAL) {
			fprintf(log_file, "%s\n", line);
			if (skip_prefix(line, "hook ", &arg)) {
				free(hook);
				hook = xstrdup(arg);
			}
		} else if (!hook || !answer(dir, hook)) {
			break;
		}
	}
	free(hook);
}

#ifdef GIT_WINDOWS_NATIVE
/* start_command() lets a program inherit only its standard handles. */
static intptr_t start(const char **argv, int in, int out)
{
	struct strvec quoted = STRVEC_INIT;
	HANDLE handles[] = {
		(HANDLE)_get_osfhandle(in), (HANDLE)_get_osfhandle(out)
	};
	char *pipes = xstrfmt("%"PRIuMAX",%"PRIuMAX,
			      (uintmax_t)(uintptr_t)handles[0],
			      (uintmax_t)(uintptr_t)handles[1]);
	intptr_t process;

	for (size_t i = 0; i < ARRAY_SIZE(handles); i++)
		SetHandleInformation(handles[i], HANDLE_FLAG_INHERIT,
				     HANDLE_FLAG_INHERIT);
	setenv("GIT_RECEIVE_HOOK_PIPE", pipes, 1);
	for (size_t i = 0; argv[i]; i++)
		strvec_pushf(&quoted, "\"%s\"", argv[i]);

	process = _spawnvp(_P_NOWAIT, argv[0], (const char *const *)quoted.v);
	if (process < 0)
		die_errno("cannot start %s", argv[0]);

	strvec_clear(&quoted);
	free(pipes);
	return process;
}

static int finish(intptr_t process)
{
	int code;

	if (_cwait(&code, process, 0) < 0)
		die_errno("cannot wait");
	return code;
}
#else
static struct child_process child = CHILD_PROCESS_INIT;

static intptr_t start(const char **argv, int in, int out)
{
	strvec_pushf(&child.env, "GIT_RECEIVE_HOOK_PIPE=%d,%d", in, out);
	strvec_pushv(&child.args, argv);
	if (start_command(&child))
		die("cannot start %s", argv[0]);
	return 0;
}

static int finish(intptr_t process UNUSED)
{
	return finish_command(&child);
}
#endif

int cmd__receive_hook_pipe(int argc, const char **argv)
{
	int request[2], reply[2];
	intptr_t process;
	char *path;

	if (argc < 4)
		usage(usage_msg);

	if (pipe(request) < 0 || pipe(reply) < 0)
		die_errno("cannot create pipes");
	fcntl(request[0], F_SETFD, FD_CLOEXEC);
	fcntl(reply[1], F_SETFD, FD_CLOEXEC);

	setenv("GIT_RECEIVE_HOOK_PIPE_HOOKS", argv[2], 1);
	process = start(argv + 3, reply[0], request[1]);
	close(reply[0]);
	close(request[1]);

	requests = xfdopen(request[0], "rb");
	replies = xfdopen(reply[1], "wb");
	path = xstrfmt("%s/log", argv[1]);
	log_file = xfopen(path, "a");
	free(path);

	sigchain_push(SIGPIPE, SIG_IGN);
	serve(argv[1]);
	fclose(log_file);
	fclose(replies);
	fclose(requests);

	return finish(process);
}
