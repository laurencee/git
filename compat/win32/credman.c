#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "credman.h"

#define CREDMAN_ARRAY_SIZE(x) (sizeof(x)/sizeof(x[0]))

const char credman_bad_input[] = "bad input";

static const char credman_oom[] = "Out of memory";

static WCHAR *utf8_to_utf16_dup(const char *str)
{
	int wlen = MultiByteToWideChar(CP_UTF8, 0, str, -1, NULL, 0);
	WCHAR *wstr;

	if (!wlen)
		return NULL;
	wstr = malloc(sizeof(WCHAR) * wlen);
	if (wstr)
		MultiByteToWideChar(CP_UTF8, 0, str, -1, wstr, wlen);
	return wstr;
}

const char *credman_parse_line(struct credman_request *req, char *buf,
			       int *end)
{
	WCHAR **field = NULL;
	char *v;
	size_t len = strlen(buf);
	int ends_in_newline = 0;

	/* strip trailing CR / LF */
	if (len && buf[len - 1] == '\n') {
		buf[--len] = 0;
		ends_in_newline = 1;
	}
	if (len && buf[len - 1] == '\r')
		buf[--len] = 0;

	if (!ends_in_newline)
		return credman_bad_input;

	if (!*buf) {
		*end = 1;
		return NULL;
	}

	v = strchr(buf, '=');
	if (!v)
		return credman_bad_input;
	*v++ = '\0';

	if (!strcmp(buf, "protocol"))
		field = &req->protocol;
	else if (!strcmp(buf, "host"))
		field = &req->host;
	else if (!strcmp(buf, "path"))
		field = &req->path;
	else if (!strcmp(buf, "username"))
		field = &req->username;
	else if (!strcmp(buf, "password"))
		field = &req->password;
	else if (!strcmp(buf, "password_expiry_utc"))
		field = &req->password_expiry_utc;
	else if (!strcmp(buf, "oauth_refresh_token"))
		field = &req->oauth_refresh_token;
	/*
	 * Ignore other lines; we don't know what they mean, but
	 * this future-proofs us when later versions of git do
	 * learn new lines, and the helpers are updated to match.
	 */

	if (field) {
		WCHAR *wv = utf8_to_utf16_dup(v);

		if (!wv)
			return credman_oom;
		free(*field);
		*field = wv;
	}
	return NULL;
}

int credman_has_target(const struct credman_request *req)
{
	return req->protocol && (req->host || req->path);
}

static int target_append(struct credman_request *req, const WCHAR *src)
{
	/* -1 for NUL */
	size_t avail = CREDMAN_ARRAY_SIZE(req->target) -
		wcslen(req->target) - 1;

	if (avail < wcslen(src))
		return -1;
	wcsncat(req->target, src, avail);
	return 0;
}

const char *credman_prepare_target(struct credman_request *req)
{
	wcscpy(req->target, L"git:");
	if (target_append(req, req->protocol) ||
	    target_append(req, L"://") ||
	    (req->username &&
	     (target_append(req, req->username) ||
	      target_append(req, L"@"))) ||
	    (req->host && target_append(req, req->host)) ||
	    (req->path &&
	     (target_append(req, L"/") || target_append(req, req->path))))
		return "target buffer overflow";
	return NULL;
}

void credman_release(struct credman_request *req)
{
	free(req->protocol);
	free(req->host);
	free(req->path);
	free(req->username);
	free(req->password);
	free(req->password_expiry_utc);
	free(req->oauth_refresh_token);
	memset(req, 0, sizeof(*req));
}

/*
 * Match an (optional) expected string and a delimiter in the target string,
 * consuming the matched text by updating the target pointer.
 */

static LPCWSTR wcsstr_last(LPCWSTR str, LPCWSTR find)
{
	LPCWSTR res = NULL, pos;
	for (pos = wcsstr(str, find); pos; pos = wcsstr(pos + 1, find))
		res = pos;
	return res;
}

static int match_part_with_last(LPCWSTR *ptarget, LPCWSTR want,
				LPCWSTR delim, int last)
{
	LPCWSTR delim_pos, start = *ptarget;
	int len;

	/* find start of delimiter (or end-of-string if delim is empty) */
	if (*delim)
		delim_pos = last ? wcsstr_last(start, delim) :
			wcsstr(start, delim);
	else
		delim_pos = start + wcslen(start);

	/*
	 * match text up to delimiter, or end of string (e.g. the '/' after
	 * host is optional if not followed by a path)
	 */
	if (delim_pos)
		len = delim_pos - start;
	else
		len = wcslen(start);

	/* update ptarget if we either found a delimiter or need a match */
	if (delim_pos || want)
		*ptarget = delim_pos ? delim_pos + wcslen(delim) : start + len;

	return !want || (!wcsncmp(want, start, len) && !want[len]);
}

static int match_part(LPCWSTR *ptarget, LPCWSTR want, LPCWSTR delim)
{
	return match_part_with_last(ptarget, want, delim, 0);
}

static int match_part_last(LPCWSTR *ptarget, LPCWSTR want, LPCWSTR delim)
{
	return match_part_with_last(ptarget, want, delim, 1);
}

/* Returns -1 if out of memory. */
static int match_cred_password(const CREDENTIALW *cred, LPCWSTR password)
{
	int ret;
	size_t wlen = cred->CredentialBlobSize / sizeof(WCHAR);
	WCHAR *cred_password = malloc((wlen + 1) * sizeof(WCHAR));

	if (!cred_password)
		return -1;
	wcsncpy_s(cred_password, wlen + 1,
		(LPCWSTR)cred->CredentialBlob, wlen);
	ret = !wcscmp(cred_password, password);
	free(cred_password);
	return ret;
}

static int match_cred(const struct credman_request *req,
		      const CREDENTIALW *cred)
{
	LPCWSTR target = cred->TargetName;
	if (req->username &&
	    wcscmp(req->username, cred->UserName ? cred->UserName : L""))
		return 0;

	return match_part(&target, L"git", L":") &&
		match_part(&target, req->protocol, L"://") &&
		match_part_last(&target, req->username, L"@") &&
		match_part(&target, req->host, L"/") &&
		match_part(&target, req->path, L"");
}

static CREDENTIALW *credman_find(const struct credman_request *req,
				 CREDENTIALW **creds, DWORD nr)
{
	DWORD i;

	/* search for the first credential that matches username */
	for (i = 0; i < nr; ++i)
		if (match_cred(req, creds[i]))
			return creds[i];
	return NULL;
}

static const char *emit_item(credman_emit_fn emit, void *data,
			     const char *what, LPCWSTR wbuf, int wlen)
{
	char *buf;
	int len;

	if (!wbuf || !wlen) {
		emit(data, what, "", 0);
		return NULL;
	}

	len = WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, NULL, 0, NULL,
	    FALSE);
	buf = malloc(len ? len : 1);
	if (!buf)
		return credman_oom;

	if (!WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, buf, len, NULL,
				 FALSE)) {
		free(buf);
		return "WideCharToMultiByte failed!";
	}

	emit(data, what, buf, len);
	free(buf);
	return NULL;
}

static const char *credman_emit(const CREDENTIALW *cred,
				credman_emit_fn emit, void *data)
{
	const char *err;
	CREDENTIAL_ATTRIBUTEW *attr;
	WCHAR *secret;
	WCHAR *line;
	WCHAR *remaining_lines;
	WCHAR *part;
	WCHAR *remaining_parts;
	DWORD j;

	err = emit_item(emit, data, "username", cred->UserName,
			cred->UserName ? wcslen(cred->UserName) : 0);
	if (err)
		return err;
	if (cred->CredentialBlobSize > 0) {
		size_t wlen = cred->CredentialBlobSize / sizeof(WCHAR);

		secret = malloc((wlen + 1) * sizeof(WCHAR));
		if (!secret)
			return credman_oom;
		wcsncpy_s(secret, wlen + 1, (LPCWSTR)cred->CredentialBlob,
			  wlen);
		line = wcstok_s(secret, L"\r\n", &remaining_lines);
		err = emit_item(emit, data, "password", line,
				line ? wcslen(line) : 0);
		while (!err && line != NULL) {
			/* a line of only '=' has no token */
			part = wcstok_s(line, L"=", &remaining_parts);
			if (part && !wcscmp(part, L"oauth_refresh_token"))
				err = emit_item(emit, data,
						"oauth_refresh_token",
						remaining_parts,
						remaining_parts ?
						wcslen(remaining_parts) : 0);
			line = wcstok_s(NULL, L"\r\n", &remaining_lines);
		}
		free(secret);
		if (err)
			return err;
	} else {
		err = emit_item(emit, data, "password",
				(LPCWSTR)cred->CredentialBlob,
				cred->CredentialBlobSize / sizeof(WCHAR));
		if (err)
			return err;
	}
	for (j = 0; j < cred->AttributeCount; j++) {
		attr = cred->Attributes + j;
		if (!wcscmp(attr->Keyword, L"git_password_expiry_utc"))
			return emit_item(emit, data, "password_expiry_utc",
					 (LPCWSTR)attr->Value,
					 attr->ValueSize / sizeof(WCHAR));
	}
	return NULL;
}

static const char *credman_build(struct credman_request *req,
				 CREDENTIALW *cred,
				 CREDENTIAL_ATTRIBUTEW *expiry_attr)
{
	WCHAR *secret;
	int wlen;

	if (req->oauth_refresh_token) {
		wlen = _scwprintf(L"%s\r\noauth_refresh_token=%s",
				  req->password, req->oauth_refresh_token);
		secret = malloc((wlen + 1) * sizeof(WCHAR));
		if (!secret)
			return credman_oom;
		_snwprintf_s(secret, wlen + 1, wlen,
			     L"%s\r\noauth_refresh_token=%s",
			     req->password, req->oauth_refresh_token);
	} else {
		secret = _wcsdup(req->password);
		if (!secret)
			return credman_oom;
	}

	cred->Flags = 0;
	cred->Type = CRED_TYPE_GENERIC;
	cred->TargetName = req->target;
	cred->Comment = (LPWSTR)L"saved by git-credential-wincred";
	cred->CredentialBlobSize = wcslen(secret) * sizeof(WCHAR);
	cred->CredentialBlob = (LPBYTE)secret;
	cred->Persist = CRED_PERSIST_LOCAL_MACHINE;
	cred->AttributeCount = 0;
	cred->Attributes = NULL;
	if (req->password_expiry_utc != NULL) {
		expiry_attr->Keyword = (LPWSTR)L"git_password_expiry_utc";
		expiry_attr->Value = (LPBYTE)req->password_expiry_utc;
		expiry_attr->ValueSize =
			wcslen(req->password_expiry_utc) * sizeof(WCHAR);
		expiry_attr->Flags = 0;
		cred->Attributes = expiry_attr;
		cred->AttributeCount = 1;
	}
	cred->TargetAlias = NULL;
	cred->UserName = req->username;
	return NULL;
}

static int same_string(LPCWSTR a, LPCWSTR b)
{
	return a && b ? !wcscmp(a, b) : a == b;
}

static int same_bytes(const BYTE *a, const BYTE *b, DWORD len)
{
	return !len || (a && b && !memcmp(a, b, len));
}

/* Whether CredWriteW() of b would leave a unchanged, apart from its time. */
static int credman_same(const CREDENTIALW *a, const CREDENTIALW *b)
{
	DWORD i;

	if (a->Flags != b->Flags || a->Type != b->Type ||
	    !same_string(a->TargetName, b->TargetName) ||
	    !same_string(a->Comment, b->Comment) ||
	    a->CredentialBlobSize != b->CredentialBlobSize ||
	    !same_bytes(a->CredentialBlob, b->CredentialBlob,
			a->CredentialBlobSize) ||
	    a->Persist != b->Persist ||
	    a->AttributeCount != b->AttributeCount ||
	    !same_string(a->TargetAlias, b->TargetAlias) ||
	    !same_string(a->UserName, b->UserName))
		return 0;

	for (i = 0; i < a->AttributeCount; i++) {
		const CREDENTIAL_ATTRIBUTEW *x = a->Attributes + i;
		const CREDENTIAL_ATTRIBUTEW *y = b->Attributes + i;

		if (!same_string(x->Keyword, y->Keyword) ||
		    x->Flags != y->Flags || x->ValueSize != y->ValueSize ||
		    !same_bytes(x->Value, y->Value, x->ValueSize))
			return 0;
	}
	return 1;
}

const char *credman_get(const struct credman_request *req,
			credman_emit_fn emit, void *data)
{
	CREDENTIALW **creds;
	CREDENTIALW *cred;
	DWORD nr;
	const char *err = NULL;

	if (!CredEnumerateW(L"git:*", 0, &nr, &creds))
		return NULL;

	cred = credman_find(req, creds, nr);
	if (cred)
		err = credman_emit(cred, emit, data);

	CredFree(creds);
	return err;
}

const char *credman_store(struct credman_request *req, int *unchanged)
{
	CREDENTIALW cred;
	CREDENTIALW *old;
	CREDENTIAL_ATTRIBUTEW expiry_attr;
	const char *err;
	int same = 0;

	if (!req->username || !req->password)
		return NULL;
	err = credman_build(req, &cred, &expiry_attr);
	if (err)
		return err;

	if (unchanged && CredReadW(cred.TargetName, cred.Type, 0, &old)) {
		same = credman_same(old, &cred);
		CredFree(old);
	}
	if (same)
		*unchanged = 1;
	else if (!CredWriteW(&cred, 0))
		err = "CredWrite failed";

	free(cred.CredentialBlob);
	return err;
}

const char *credman_erase(const struct credman_request *req)
{
	CREDENTIALW **creds;
	DWORD nr, i;
	const char *err = NULL;

	if (!CredEnumerateW(L"git:*", 0, &nr, &creds))
		return NULL;

	for (i = 0; !err && i < nr; ++i) {
		int match = match_cred(req, creds[i]);

		if (match && req->password)
			match = match_cred_password(creds[i], req->password);
		if (match < 0)
			err = credman_oom;
		else if (match)
			CredDeleteW(creds[i]->TargetName, creds[i]->Type, 0);
	}

	CredFree(creds);
	return err;
}
