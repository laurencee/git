/*
 * A git credential helper that interface with Windows' Credential Manager
 *
 */
#include <windows.h>
#include <stdio.h>
#include <io.h>
#include <fcntl.h>
#include <wincred.h>

/* Git runs the same code in-process for this helper. */
#include "../../../compat/win32/credman.c"

/* common helpers */

#ifndef _MSC_VER
__attribute__((format (printf, 1, 2)))
#endif
static void die(const char *err, ...)
{
	char msg[4096];
	va_list params;
	va_start(params, err);
	vsnprintf(msg, sizeof(msg), err, params);
	fprintf(stderr, "%s\n", msg);
	va_end(params);
	exit(1);
}

static struct credman_request req;

static void write_item(void *data, const char *what, const char *buf, int len)
{
	(void)data;
	printf("%s=", what);
	fwrite(buf, 1, len, stdout);
	putchar('\n');
}

static void read_credential(void)
{
	char *buf = calloc(CREDMAN_LINE_ALLOC, sizeof(*buf));
	int end = 0;

	while (!end && fgets(buf, CREDMAN_LINE_ALLOC, stdin)) {
		const char *err = credman_parse_line(&req, buf, &end);

		if (err == credman_bad_input)
			die("bad input: %s", buf);
		if (err)
			die("%s", err);
	}

	free(buf);
}

int main(int argc, char *argv[])
{
	const char *usage =
	    "usage: git credential-wincred <get|store|erase>\n";
	const char *err;

	if (!argv[1])
		die("%s", usage);

	/* git use binary pipes to avoid CRLF-issues */
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);

	read_credential();

	if (!credman_has_target(&req))
		return 0;

	/* prepare 'target', the unique key for the credential */
	err = credman_prepare_target(&req);
	if (err)
		die("%s", err);

	if (!strcmp(argv[1], "get"))
		err = credman_get(&req, write_item, NULL);
	else if (!strcmp(argv[1], "store"))
		err = credman_store(&req, NULL);
	else if (!strcmp(argv[1], "erase"))
		err = credman_erase(&req);
	/* otherwise, ignore unknown action */
	if (err)
		die("%s", err);
	return 0;
}
