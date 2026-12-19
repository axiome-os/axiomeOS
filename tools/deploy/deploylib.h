/* deploylib.h - shared library for the axiomeOS deployment utilities.
 *
 * Implements the .aximage image format (docs/deployment.md section 2):
 * manifest.json (minimal JSON), SHA-256 checksums, tar container,
 * safe archive member names, version comparison, and image
 * build / verify / extract.
 */
#ifndef DEPLOYLIB_H
#define DEPLOYLIB_H

#include <stddef.h>
#include <stdint.h>

/* Values required by docs/deployment.md section 2.3. */
#define DEP_IMAGE_FORMAT_VERSION 1
#define DEP_DISTRIBUTION "axiomeOS"
#define DEP_ARCHITECTURE "x86_64"
#define DEP_BOOT_MODE_UEFI "uefi"
#define DEP_FILESYSTEM_AXFS2 "axfs2"

#define DEP_MANIFEST_NAME "manifest.json"
#define DEP_VERSION_NAME "metadata/version"
#define DEP_CHECKSUMS_NAME "metadata/checksums"

#define DEP_REQUIRED_TOP_DIRS 3

/* Exit code for library results. */
#define DEP_OK 0
#define DEP_ERR (-1)

/* Verify a path is a safe, relative POSIX archive member name.
 * Rejects absolute paths, backslashes and ".." or empty components. */
int dl_safe_member_name(const char *name);

/* Return 1 if version a >= version b (dotted numeric versions). */
int dl_version_at_least(const char *a, const char *b);

/* Compute the SHA-256 of data into out (65 bytes: 64 hex + NUL).
 * Returns 0 on success. */
int dl_sha256_hex(const uint8_t *data, size_t len, char out[65]);

/* ---- manifest ---- */

typedef struct {
    int format_version;
    char distribution[64];
    char release[64];
    char architecture[64];
    char boot_mode[64];
    char filesystem[64];
    char minimum_deploy_version[64];
    char (*components)[64];
    int ncomponents;
    char (*checksum_paths)[256];
    char (*checksum_digests)[65];
    int nchecksums;
} dep_manifest_t;

/* Parse manifest.json text into m. Returns 0 on success. */
int dl_manifest_parse(const char *json, dep_manifest_t *m);

/* Release the manifest's owned arrays. */
void dl_manifest_free(dep_manifest_t *m);

/* Validate the manifest fields and version ordering.
 * Returns 0 on success. */
int dl_manifest_validate(const dep_manifest_t *m);

/* Serialize the manifest (with checksums) into out, mimicking
 * json.dumps(manifest, indent=2, sort_keys=True) + "\\n".
 * Returns the number of bytes written, or -1 on failure. */
long dl_manifest_serialize(const dep_manifest_t *m, char *out, size_t outsz);

/* ---- .aximage build / verify / extract ---- */

int dl_build_image(const char *root, const char *out_path);
int dl_verify_image(const char *path, dep_manifest_t *manifest);
int dl_extract_image(const char *path, const char *dest);

#endif
