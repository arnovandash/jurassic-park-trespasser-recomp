/* Removes a test's own folder without a shell (Windows has no rm): only a "jpt_" folder directly inside TMPDIR (or /tmp), and a
 * link inside it is removed itself, never followed. */
#ifndef JPT_TESTS_TEMP_TREE_H
#define JPT_TESTS_TEMP_TREE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpt_fs.h"

#define TEMP_TREE_MAX_DEPTH 16

typedef struct {
    const char* dir;
    int depth;
    int ok;
} temp_tree_walk_t;

static int temp_tree_empty(const char* dir, int depth);

static void temp_tree_visit(const char* name, int is_dir, void* user) {
    temp_tree_walk_t* w = (temp_tree_walk_t*)user;
    char path[JPT_PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", w->dir, name) >= (int)sizeof path) {
        w->ok = 0;
        return;
    }
    if (jpt_fs_is_link(path)) {
        if (!jpt_fs_remove(path) && !jpt_fs_remove_dir(path)) w->ok = 0;
    } else if (is_dir) {
        if (!temp_tree_empty(path, w->depth + 1) || !jpt_fs_remove_dir(path)) w->ok = 0;
    } else if (!jpt_fs_remove(path)) {
        w->ok = 0;
    }
}

static int temp_tree_empty(const char* dir, int depth) {
    temp_tree_walk_t w = { dir, depth, 1 };
    if (depth > TEMP_TREE_MAX_DEPTH) return 0;
    return jpt_fs_list(dir, temp_tree_visit, &w) && w.ok;
}

static int temp_tree_remove(const char* root) {
    const char* tmp = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    size_t n = strlen(tmp);
    const char* leaf;
    if (!root || strncmp(root, tmp, n) != 0 || (root[n] != '/' && root[n] != '\\')) return 0;
    leaf = root + n + 1;
    if (strncmp(leaf, "jpt_", 4) != 0 || strchr(leaf, '/') || strchr(leaf, '\\') || strstr(leaf, "..")) return 0;
    if (!jpt_fs_exists(root)) return 1;
    if (jpt_fs_is_link(root)) return 0;
    return temp_tree_empty(root, 0) && jpt_fs_remove_dir(root);
}

#endif
