#ifndef COMPAT_WIN32_CREDMAN_H
#define COMPAT_WIN32_CREDMAN_H

/*
 * The Credential Manager operations of git-credential-wincred.  Git runs
 * them in-process for that helper, and the helper includes credman.c, so
 * this must not depend on the rest of Git.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>

/* The line buffer size of the helper, which rejects longer lines. */
#define CREDMAN_LINE_ALLOC (100 * 1024)

/* The helper's input, as UTF-16, and the Credential Manager target. */
struct credman_request {
	WCHAR *protocol, *host, *path, *username, *password,
		*password_expiry_utc, *oauth_refresh_token;
	WCHAR target[1024];
};

/*
 * Functions returning "const char *" return NULL on success and otherwise
 * the message with which the helper dies.
 */

/* The error for a malformed line, which the helper reports with the line. */
extern const char credman_bad_input[];

/*
 * Parse one line of the helper's input as read by fgets() into a buffer of
 * CREDMAN_LINE_ALLOC bytes.  This strips the line ending in place, and sets
 * *end at the blank line that ends the input.
 */
const char *credman_parse_line(struct credman_request *req, char *buf,
			       int *end);

/* Whether the input names a target; the helper does nothing otherwise. */
int credman_has_target(const struct credman_request *req);

/* Build req->target, the Credential Manager key for the credential. */
const char *credman_prepare_target(struct credman_request *req);

void credman_release(struct credman_request *req);

typedef void (*credman_emit_fn)(void *data, const char *key,
				const char *value, int len);

/* Emit the helper's output for "get", as UTF-8. */
const char *credman_get(const struct credman_request *req,
			credman_emit_fn emit, void *data);

/*
 * Write the credential for "store".  With unchanged, skip writing an entry
 * that would not change apart from its time, and set *unchanged then.
 */
const char *credman_store(struct credman_request *req, int *unchanged);

/* Delete the credentials that "erase" matches. */
const char *credman_erase(const struct credman_request *req);

#endif
