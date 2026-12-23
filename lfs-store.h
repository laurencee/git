#ifndef LFS_STORE_H
#define LFS_STORE_H

struct repository;
struct strbuf;

/* Git LFS only takes shorter content for a pointer. */
#define LFS_POINTER_MAX_LEN 1024

/*
 * Convert content the way "git lfs filter-process" would, without starting
 * it, using the local object store of Git LFS in the repository.
 *
 * Both functions return 1 after putting the result in "dst", or 0 if Git LFS
 * itself is needed, for example to download an object or because of a
 * setting only it understands.
 */

/*
 * Store the content of "fd", or of "src" if "fd" is negative, and produce
 * its pointer. If it returns 0, "fd" is back at the start of the file.
 */
int lfs_store_clean(struct repository *r, const char *src, size_t len, int fd,
		    struct strbuf *dst);

/* Produce the content the pointer in "src" refers to. */
int lfs_store_smudge(struct repository *r, const char *src, size_t len,
		     struct strbuf *dst);

/*
 * Return whether "src" is a pointer that these functions handle, and the size
 * of the content it refers to.
 */
int lfs_store_pointer_size(struct repository *r, const char *src, size_t len,
			   size_t *size);

/*
 * Return the path and size of the object in the store that the pointer in
 * "src" refers to, or NULL if Git LFS itself is needed.
 */
char *lfs_store_object(struct repository *r, const char *src, size_t len,
		       size_t *size);

/*
 * Return whether "src" is a pointer to an object that is not in the store, so
 * that Git LFS would have to download it.
 */
int lfs_store_lacks(struct repository *r, const char *src, size_t len);

/*
 * The environment variable that tells "git-lfs" what it would otherwise start
 * several Git commands to find out. It contains the configuration, and so may
 * contain credentials.
 */
#define GIT_LFS_REPO_INFO_ENVIRONMENT "GIT_LFS_REPO_INFO"

/*
 * Return an assignment of that variable for a "git-lfs" process that starts
 * in the current directory, or NULL if it has to find out itself.
 *
 * The value consists of fields that each end with a 0x01 byte: the version of
 * this format; the output of "git rev-parse --is-bare-repository --git-dir
 * --git-common-dir --show-toplevel"; three times "1" or "0" for whether the
 * index has a ".lfsconfig" file, whether HEAD has one, and whether the process
 * will probably have to download objects; and the output of "git config --list
 * -z --show-scope", with 0x01 in place of NUL.
 */
char *lfs_repo_info(struct repository *r, int expects_download);

#endif
