#ifndef RECEIVE_HOOK_PIPE_H
#define RECEIVE_HOOK_PIPE_H

struct repository;
struct strbuf;

/*
 * A server that starts git-receive-pack(1) can answer the "pre-receive",
 * "update" and "post-receive" hooks itself, over a pair of pipes, instead of
 * having a program started for each of them. See "HOOK PIPE" in
 * Documentation/git-receive-pack.adoc for the protocol.
 */

/*
 * Take over the pipes named in the environment, if any, and hide them from
 * child processes.
 */
void receive_hook_pipe_init(void);

/*
 * Whether to ask the server about this hook. This is only so when the file in
 * the repository's own hooks directory is the only hook for the event.
 */
int receive_hook_pipe_handles(struct repository *r, const char *hook_name);

/* Add one line to a request. Returns -1 if it is too long for a packet. */
int receive_hook_pipe_add(struct strbuf *request, const char *key,
			  const char *value);

/* These are called with SIGPIPE ignored. */
struct receive_hook_pipe_output {
	void (*message)(const char *data, size_t len);
	void (*keepalive)(void);
};

enum receive_hook_pipe_result {
	RECEIVE_HOOK_PIPE_OK,
	RECEIVE_HOOK_PIPE_DECLINED,
	/* The server leaves this hook to the file in the hooks directory. */
	RECEIVE_HOOK_PIPE_FALLBACK,
	RECEIVE_HOOK_PIPE_FAILED,
};

/*
 * Send the lines in "request", which start with the "hook" line, and wait for
 * the answer. Until then, the server can read objects of the repository over
 * the pipe.
 */
enum receive_hook_pipe_result
receive_hook_pipe_run(struct repository *r, const char *hook_name,
		      struct strbuf *request,
		      const struct receive_hook_pipe_output *output);

#endif
