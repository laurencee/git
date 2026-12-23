#include "git-compat-util.h"
#include "abspath.h"
#include "config.h"
#include "dir.h"
#include "environment.h"
#include "gettext.h"
#include "hash.h"
#include "hex.h"
#include "hook.h"
#include "lfs-store.h"
#include "object-name.h"
#include "path.h"
#include "read-cache-ll.h"
#include "repository.h"
#include "strbuf.h"
#include "tempfile.h"
#include "utf8.h"

#define POINTER_START "version https://git-lfs.github.com/spec/v1\noid sha256:"
#define POINTER_SIZE "\nsize "

/* Windows allows 32,767 characters for an environment variable. */
#define REPO_INFO_MAX_LEN 30000

#define CHUNK_LEN (1024 * 1024)

/* Larger files are read twice if the store does not have them yet. */
#define IN_MEMORY_LEN (64 * 1024 * 1024)

struct content_hash {
	struct git_hash_ctx ctx;
	void *cng;
};

#ifdef GIT_WINDOWS_NATIVE
#include "compat/win32/lazyload.h"

/*
 * From this size on, the SHA-256 instructions that Windows uses save more
 * time than loading its DLL takes.
 */
#define CNG_MIN_LEN (1024 * 1024)

/* BCRYPT_SHA256_ALG_HANDLE in bcrypt.h */
#define CNG_SHA256 ((void *)(uintptr_t)0x41)

DECLARE_PROC_ADDR(bcrypt.dll, LONG, WINAPI, BCryptCreateHash, void *, void **,
		  UCHAR *, ULONG, UCHAR *, ULONG, ULONG);
DECLARE_PROC_ADDR(bcrypt.dll, LONG, WINAPI, BCryptHashData, void *, UCHAR *,
		  ULONG, ULONG);
DECLARE_PROC_ADDR(bcrypt.dll, LONG, WINAPI, BCryptFinishHash, void *, UCHAR *,
		  ULONG, ULONG);
DECLARE_PROC_ADDR(bcrypt.dll, LONG, WINAPI, BCryptDestroyHash, void *);

static void *cng_start(uintmax_t len)
{
	void *hash;

	if (len < CNG_MIN_LEN || !INIT_PROC_ADDR(BCryptCreateHash) ||
	    !INIT_PROC_ADDR(BCryptHashData) ||
	    !INIT_PROC_ADDR(BCryptFinishHash) ||
	    !INIT_PROC_ADDR(BCryptDestroyHash) ||
	    BCryptCreateHash(CNG_SHA256, &hash, NULL, 0, NULL, 0, 0))
		return NULL;
	return hash;
}

static void cng_update(void *hash, const char *buf, size_t len)
{
	if (BCryptHashData(hash, (UCHAR *)buf, len, 0))
		die(_("could not hash the content of a Git LFS object"));
}

static void cng_end(void *hash, unsigned char *out)
{
	if (BCryptFinishHash(hash, out, GIT_SHA256_RAWSZ, 0))
		die(_("could not hash the content of a Git LFS object"));
	BCryptDestroyHash(hash);
}
#else
#define cng_start(len) ((void)(len), NULL)
#define cng_update(hash, buf, len) do { } while (0)
#define cng_end(hash, out) do { } while (0)
#endif

/* "len" is the expected length, which only affects the speed. */
static void content_hash_init(struct content_hash *hash, uintmax_t len)
{
	hash->cng = cng_start(len);
	if (!hash->cng)
		git_hash_init(&hash->ctx, &hash_algos[GIT_HASH_SHA256]);
}

static void content_hash_update(struct content_hash *hash, const char *buf,
				size_t len)
{
	if (hash->cng)
		cng_update(hash->cng, buf, len);
	else
		git_hash_update(&hash->ctx, buf, len);
}

static void content_hash_end(struct content_hash *hash, unsigned char *out)
{
	if (hash->cng)
		cng_end(hash->cng, out);
	else
		git_hash_final(out, &hash->ctx);
}

static int find_unsupported_setting(const char *var, const char *value UNUSED,
				    const struct config_context *ctx UNUSED,
				    void *found)
{
	if (!strcmp(var, "lfs.fetchinclude") ||
	    !strcmp(var, "lfs.fetchexclude") ||
	    starts_with(var, "lfs.extension."))
		*(int *)found = 1;
	return 0;
}

static int find_unsupported_in_lfsconfig(const char *var, const char *value,
					 const struct config_context *ctx,
					 void *found)
{
	/* Git LFS follows these. */
	if (!strcmp(var, "include.path") || starts_with(var, "includeif."))
		*(int *)found = 1;
	return find_unsupported_setting(var, value, ctx, found);
}

/*
 * Look at ".lfsconfig" where Git LFS does: in the working tree, or else in
 * the index, or else in HEAD. Leave a file with errors, such as one with
 * conflict markers, to Git LFS.
 */
static int lfsconfig_is_supported(struct repository *r)
{
	const char *work_tree = repo_get_work_tree(r);
	const struct config_options opts = {
		.error_action = CONFIG_ERROR_SILENT,
	};
	struct object_id oid;
	int unsupported = 0, ret = 0;
	char *path;

	if (!work_tree || !r->index || !r->index->initialized)
		return 0;

	path = xstrfmt("%s/.lfsconfig", work_tree);
	if (file_exists(path))
		ret = git_config_from_file_with_options(
			find_unsupported_in_lfsconfig, path, &unsupported,
			CONFIG_SCOPE_UNKNOWN, &opts);
	else if (!repo_get_oid(r, ":.lfsconfig", &oid) ||
		 !repo_get_oid(r, "HEAD:.lfsconfig", &oid))
		ret = git_config_from_blob_oid(
			find_unsupported_in_lfsconfig, ".lfsconfig", r, &oid,
			&unsupported, CONFIG_SCOPE_UNKNOWN);
	free(path);

	return !ret && !unsupported;
}

/*
 * Git LFS sets up a repository, including the hook that uploads objects, the
 * first time it runs there. Leave that to it.
 */
static int lfs_is_set_up(struct repository *r)
{
	const char *value;

	return !repo_config_get_string_tmp(r, "lfs.repositoryformatversion",
					   &value) &&
	       !strcmp(value, "0") &&
	       (!repo_config_get_string_tmp(r, "hook.lfs-pre-push.command",
					    &value) ||
		find_hook(r, "pre-push"));
}

static char *find_store(struct repository *r)
{
	const char *storage;
	int unsupported = 0;

	if (!r->gitdir || !lfs_is_set_up(r))
		return NULL;

	repo_config(r, find_unsupported_setting, &unsupported);
	if (unsupported || !lfsconfig_is_supported(r))
		return NULL;

	if (repo_config_get_string_tmp(r, "lfs.storage", &storage) || !*storage)
		storage = "lfs";
	if (!is_absolute_path(storage))
		return xstrfmt("%s/%s", repo_get_common_dir(r), storage);
#ifdef GIT_WINDOWS_NATIVE
	/* Git LFS takes paths without a drive or a root as relative. */
	if (!has_dos_drive_prefix(storage) || !is_dir_sep(storage[2]))
		return NULL;
#endif
	return xstrdup(storage);
}

static const char *get_store(struct repository *r)
{
	static struct repository *store_repo;
	static char *store;

	if (store_repo != r) {
		free(store);
		store = find_store(r);
		store_repo = r;
	}
	return store;
}

static void object_path(struct strbuf *path, const char *store,
			const char *hex)
{
	strbuf_reset(path);
	strbuf_addf(path, "%s/objects/%.2s/%.2s/%.64s", store, hex, hex + 2,
		    hex);
}

/* Only accept pointers exactly as Git LFS writes them. */
static int parse_pointer(const char *src, size_t len, const char **hex,
			 size_t *size)
{
	struct strbuf canonical = STRBUF_INIT;
	unsigned char hash[GIT_SHA256_RAWSZ];
	const char *p = src;
	uintmax_t value = 0;
	int ret;

	if (len >= LFS_POINTER_MAX_LEN ||
	    !skip_prefix_mem(p, len, POINTER_START, &p, &len) ||
	    len <= GIT_SHA256_HEXSZ || hex_to_bytes(hash, p, sizeof(hash)))
		return 0;
	*hex = p;
	p += GIT_SHA256_HEXSZ;
	len -= GIT_SHA256_HEXSZ;

	if (!skip_prefix_mem(p, len, POINTER_SIZE, &p, &len))
		return 0;
	for (; len && isdigit(*p); p++, len--) {
		if (value >= maximum_signed_value_of_type(intmax_t) / 10)
			return 0;
		value = value * 10 + *p - '0';
	}
	if (!value || value > maximum_signed_value_of_type(ssize_t))
		return 0;
	*size = value;

	strbuf_addf(&canonical, POINTER_START "%s" POINTER_SIZE "%"PRIuMAX"\n",
		    hash_to_hex_algop(hash, &hash_algos[GIT_HASH_SHA256]),
		    value);
	ret = len == 1 && canonical.len == (size_t)(p + len - src) &&
	      !memcmp(canonical.buf, src, canonical.len);
	strbuf_release(&canonical);
	return ret;
}

/* Get where in the store the object is whose pointer is in "src". */
static int find_object(struct repository *r, const char *src, size_t len,
		       struct strbuf *path, size_t *size)
{
	const char *hex, *store, *skip = getenv("GIT_LFS_SKIP_SMUDGE");

	if ((skip && *skip) || !parse_pointer(src, len, &hex, size) ||
	    !(store = get_store(r)))
		return 0;

	object_path(path, store, hex);
	return 1;
}

int lfs_store_lacks(struct repository *r, const char *src, size_t len)
{
	struct strbuf path = STRBUF_INIT;
	size_t size;
	int ret = find_object(r, src, len, &path, &size) &&
		  !file_exists(path.buf);

	strbuf_release(&path);
	return ret;
}

int lfs_store_pointer_size(struct repository *r, const char *src, size_t len,
			   size_t *size)
{
	const char *hex;

	return parse_pointer(src, len, &hex, size) && get_store(r);
}

char *lfs_store_object(struct repository *r, const char *src, size_t len,
		       size_t *size)
{
	struct strbuf path = STRBUF_INIT;
	struct stat st;

	if (find_object(r, src, len, &path, size) && !stat(path.buf, &st) &&
	    S_ISREG(st.st_mode) && (uintmax_t)st.st_size == *size)
		return strbuf_detach(&path, NULL);
	strbuf_release(&path);
	return NULL;
}

int lfs_store_smudge(struct repository *r, const char *src, size_t len,
		     struct strbuf *dst)
{
	struct strbuf path = STRBUF_INIT, content = STRBUF_INIT;
	struct stat st;
	size_t size;
	int fd, ret = 0;

	if (!find_object(r, src, len, &path, &size))
		return 0;

	fd = open(path.buf, O_RDONLY);
	if (fd < 0)
		goto done;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) &&
	    (uintmax_t)st.st_size == size) {
		strbuf_grow(&content, size);
		if (read_in_full(fd, content.buf, size) == (ssize_t)size) {
			strbuf_setlen(&content, size);
			strbuf_swap(dst, &content);
			ret = 1;
		}
	}
	close(fd);

done:
	strbuf_release(&content);
	strbuf_release(&path);
	return ret;
}

/* Git LFS passes on pointers, and content that starts like one, unchanged. */
static int may_be_pointer(const char *buf, size_t len)
{
	len = len < LFS_POINTER_MAX_LEN ? len : LFS_POINTER_MAX_LEN;
	return memmem(buf, len, "git-lfs", 7) ||
	       memmem(buf, len, "git-media", 9) ||
	       memmem(buf, len, "hawser", 6);
}

static struct tempfile *create_object_file(struct repository *r,
					   const char *store)
{
	char *template = xstrfmt("%s/tmp/git-XXXXXX", store);
	struct tempfile *tmp = NULL;

	if (!safe_create_leading_directories(r, template))
		tmp = mks_tempfile_m(template, 0666);
	free(template);
	return tmp;
}

static int hash_buffer(const char *buf, size_t len, unsigned char *hash)
{
	struct content_hash content_hash;

	if (!len || may_be_pointer(buf, len))
		return -1;

	content_hash_init(&content_hash, len);
	while (len) {
		size_t n = len < CHUNK_LEN ? len : CHUNK_LEN;

		content_hash_update(&content_hash, buf, n);
		buf += n;
		len -= n;
	}
	content_hash_end(&content_hash, hash);
	return 0;
}

/* Also copies the content to "out" unless that is negative. */
static int hash_fd(int fd, uintmax_t len, int out, unsigned char *hash)
{
	struct content_hash content_hash;
	char *buf = xmalloc(CHUNK_LEN);
	uintmax_t done = 0;
	ssize_t n;

	content_hash_init(&content_hash, len);
	while ((n = read_in_full(fd, buf, CHUNK_LEN)) > 0) {
		if ((!done && may_be_pointer(buf, n)) ||
		    (out >= 0 && write_in_full(out, buf, n) < 0))
			break;
		content_hash_update(&content_hash, buf, n);
		done += n;
	}
	free(buf);
	content_hash_end(&content_hash, hash);
	return n || done != len ? -1 : 0;
}

/* Returns 1 if the object is in the store, with the right size, at the end. */
static int store_object(struct repository *r, const char *store,
			const char *src, size_t len, int fd,
			const unsigned char *hash)
{
	struct strbuf path = STRBUF_INIT;
	struct tempfile *tmp = NULL;
	unsigned char copied_hash[GIT_MAX_RAWSZ];
	struct stat st;
	int ret = 0;

	object_path(&path, store,
		    hash_to_hex_algop(hash, &hash_algos[GIT_HASH_SHA256]));
	if (!stat(path.buf, &st)) {
		ret = S_ISREG(st.st_mode) && (uintmax_t)st.st_size == len;
		goto done;
	}

	tmp = create_object_file(r, store);
	if (!tmp)
		goto done;
	if (fd < 0) {
		if (write_in_full(tmp->fd, src, len) < 0)
			goto done;
	} else if (lseek(fd, 0, SEEK_SET) < 0 ||
		   hash_fd(fd, len, tmp->fd, copied_hash) ||
		   memcmp(copied_hash, hash, GIT_SHA256_RAWSZ)) {
		/* The file has changed since it was hashed. */
		goto done;
	}
	ret = !close_tempfile_gently(tmp) &&
	      !safe_create_leading_directories(r, path.buf) &&
	      !rename_tempfile(&tmp, path.buf) &&
	      !adjust_shared_perm(r, path.buf);

done:
	delete_tempfile(&tmp);
	strbuf_release(&path);
	return ret;
}

int lfs_store_clean(struct repository *r, const char *src, size_t len, int fd,
		    struct strbuf *dst)
{
	const char *store = get_store(r);
	unsigned char hash[GIT_MAX_RAWSZ];
	int large_fd = -1, ret = 0;
	char *buf = NULL;
	struct stat st;

	if (!store)
		return 0;

	if (fd >= 0) {
		/* If Git LFS has to do it after all, it reads "fd" again. */
		if (fstat(fd, &st) || !S_ISREG(st.st_mode))
			return 0;
		len = xsize_t(st.st_size);
		if (len < IN_MEMORY_LEN) {
			/* The extra byte is for a file that has grown. */
			buf = xmalloc(len + 1);
			if (read_in_full(fd, buf, len + 1) != (ssize_t)len)
				goto done;
			src = buf;
		} else {
			large_fd = fd;
		}
	}

	/*
	 * Hash the content before writing any of it, as the store often has
	 * the object: "git diff" converts a modified file each time.
	 */
	if (large_fd < 0 ? hash_buffer(src, len, hash) :
			   hash_fd(large_fd, len, -1, hash))
		goto done;

	ret = store_object(r, store, src, len, large_fd, hash);
	if (ret) {
		strbuf_reset(dst);
		strbuf_addf(dst, POINTER_START "%s" POINTER_SIZE "%"PRIuMAX"\n",
			    hash_to_hex_algop(hash, &hash_algos[GIT_HASH_SHA256]),
			    (uintmax_t)len);
	}

done:
	if (!ret && fd >= 0 && lseek(fd, 0, SEEK_SET) < 0)
		die_errno(_("unable to rewind file for the filter"));
	free(buf);
	return ret;
}

struct config_list {
	struct strbuf *buf;
	int has_separator;
};

static int add_config(const char *var, const char *value,
		      const struct config_context *ctx, void *data)
{
	struct config_list *list = data;
	size_t start = list->buf->len;

	strbuf_addstr(list->buf, var);
	if (value)
		strbuf_addf(list->buf, "\n%s", value);
	if (strchr(list->buf->buf + start, '\1'))
		list->has_separator = 1;
	strbuf_insertf(list->buf, start, "%s\1",
		       config_scope_name(ctx->kvi->scope));
	strbuf_addch(list->buf, '\1');
	return 0;
}

static int index_has_lfsconfig(struct repository *r)
{
	struct object_id oid;

	/*
	 * A new clone has no index yet. Reading it would only start the file
	 * system monitor.
	 */
	if (!r->index->initialized && !file_exists(repo_get_index_file(r)))
		return 0;
	return !repo_get_oid(r, ":.lfsconfig", &oid);
}

char *lfs_repo_info(struct repository *r, int expects_download)
{
	struct strbuf info = STRBUF_INIT;
	struct config_list list = { .buf = &info };
	struct config_options opts = { .respect_includes = 1 };
	const char *work_tree;
	struct object_id oid;

	/* With GIT_CONFIG, "git config" reads only that file. */
	if (!r->gitdir || getenv(CONFIG_ENVIRONMENT))
		return NULL;

	opts.git_dir = repo_get_git_dir(r);
	opts.commondir = repo_get_common_dir(r);
	work_tree = repo_get_work_tree(r);

	strbuf_addf(&info, GIT_LFS_REPO_INFO_ENVIRONMENT "=1\1%s\n%s\n%s",
		    is_bare_repository(r) ? "true" : "false", opts.git_dir,
		    opts.commondir);
	if (work_tree)
		strbuf_addf(&info, "\n%s", work_tree);
	strbuf_addf(&info, "\1%d%d%d\1", index_has_lfsconfig(r),
		    !repo_get_oid(r, "HEAD:.lfsconfig", &oid),
		    !!expects_download);

	if (config_with_options(add_config, &list, NULL, r, &opts) < 0 ||
	    list.has_separator || info.len > REPO_INFO_MAX_LEN ||
	    !is_utf8(info.buf))
		strbuf_reset(&info);

	if (!info.len) {
		strbuf_release(&info);
		return NULL;
	}
	return strbuf_detach(&info, NULL);
}
