#ifndef AXFS2_MANIFEST_H
#define AXFS2_MANIFEST_H

/* Generate an axfs2 root manifest from the system/ tree.
 * Port of axfs2_manifest_from_tree from tools/deploy/axdeploy.c.
 * Returns 0 on success, -1 on failure. */
int axfs2_manifest_from_tree(const char *system_dir,
                              const char *manifest_path);

#endif
