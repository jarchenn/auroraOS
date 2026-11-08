/* 1.3: sandbox grants (core/users.h, D-1.3-6..8). Portable: the decisions
 * only, on normalised absolute paths. The system call layer (syscall.c,
 * process.c, sys_users.c) asks these functions before acting and writes
 * the denials to the audit log. */
#include "core/users.h"
#include "lib.h"

bool sb_within(const char *base, const char *path)
{
    if (!strcmp(base, "/"))
        return path[0] == '/';
    size_t n = strlen(base);
    return !strncmp(base, path, n) && (path[n] == 0 || path[n] == '/');
}

bool sb_device_implicit(const char *path)
{
    static const char *const ok[] = { "/dev/null", "/dev/zero", "/dev/random", "/dev/urandom", "/dev/tty" };
    for (size_t i = 0; i < ARRAY_LEN(ok); i++)
        if (!strcmp(path, ok[i]))
            return true;
    return false;
}

static bool normalised(const char *p)
{
    char norm[VFS_PATH_MAX + 1];
    if (p[0] != '/' || vfs_normalize("/", p, norm, sizeof norm) != VFS_OK)
        return false;
    return !strcmp(norm, p);
}

static bool bounded(const char *s, size_t cap)
{
    for (size_t i = 0; i < cap; i++)
        if (!s[i])
            return true;
    return false;
}

int sb_from_abi(const struct aurora_sandbox *in, struct sandbox *out)
{
    memset(out, 0, sizeof *out);
    if (in->flags & ~(AURORA_SB_NET | AURORA_SB_DISPLAY | AURORA_SB_IPC | AURORA_SB_ACTIVE))
        return VFS_EINVAL;
    if (in->ndirs > AURORA_SB_DIRS || in->ndevs > AURORA_SB_DEVS)
        return VFS_EINVAL;
    out->flags = in->flags & (AURORA_SB_NET | AURORA_SB_DISPLAY | AURORA_SB_IPC);
    for (uint32_t i = 0; i < in->ndirs; i++) {
        const char *p = in->dirs[i].path;
        uint32_t acc = in->dirs[i].access;
        if (!bounded(p, sizeof in->dirs[i].path) || !normalised(p) || acc == 0 ||
            (acc & ~(AURORA_SB_READ | AURORA_SB_WRITE)))
            return VFS_EINVAL;
        str_copy(out->dirs[i].path, p, sizeof out->dirs[i].path);
        out->dirs[i].access = acc;
    }
    out->ndirs = in->ndirs;
    for (uint32_t i = 0; i < in->ndevs; i++) {
        const char *d = in->devs[i];
        if (!bounded(d, sizeof in->devs[i]) || !str_starts_with(d, "/dev/") || !normalised(d))
            return VFS_EINVAL;
        str_copy(out->devs[i], d, sizeof out->devs[i]);
    }
    out->ndevs = in->ndevs;
    return VFS_OK;
}

void sb_to_abi(const struct sandbox *in, struct aurora_sandbox *out)
{
    memset(out, 0, sizeof *out);
    if (!in)
        return;
    out->flags = in->flags | AURORA_SB_ACTIVE;
    out->ndirs = in->ndirs;
    out->ndevs = in->ndevs;
    for (uint32_t i = 0; i < in->ndirs; i++) {
        str_copy(out->dirs[i].path, in->dirs[i].path, sizeof out->dirs[i].path);
        out->dirs[i].access = in->dirs[i].access;
    }
    for (uint32_t i = 0; i < in->ndevs; i++)
        str_copy(out->devs[i], in->devs[i], sizeof out->devs[i]);
}

bool sb_allows(const struct sandbox *s, const char *path, uint32_t access)
{
    /* Each access bit may come from a different grant (r on /a, w on /a/b). */
    for (uint32_t bit = AURORA_SB_READ; bit <= AURORA_SB_WRITE; bit <<= 1) {
        if (!(access & bit))
            continue;
        bool ok = false;
        for (uint32_t i = 0; i < s->ndirs && !ok; i++)
            ok = (s->dirs[i].access & bit) && sb_within(s->dirs[i].path, path);
        if (!ok)
            return false;
    }
    return true;
}

bool sb_allows_entry(const struct sandbox *s, const char *path)
{
    for (uint32_t i = 0; i < s->ndirs; i++)
        if ((s->dirs[i].access & AURORA_SB_WRITE) && sb_within(s->dirs[i].path, path) &&
            strcmp(s->dirs[i].path, path))
            return true;
    return false;
}

bool sb_allows_device(const struct sandbox *s, const char *path)
{
    if (sb_device_implicit(path))
        return true;
    for (uint32_t i = 0; i < s->ndevs; i++)
        if (!strcmp(s->devs[i], path))
            return true;
    return false;
}

bool sb_subset(const struct sandbox *inner, const struct sandbox *outer)
{
    if (inner->flags & ~outer->flags)
        return false;
    for (uint32_t i = 0; i < inner->ndirs; i++)
        if (!sb_allows(outer, inner->dirs[i].path, inner->dirs[i].access))
            return false;
    for (uint32_t i = 0; i < inner->ndevs; i++)
        if (!sb_allows_device(outer, inner->devs[i]))
            return false;
    return true;
}

bool sb_contains(const struct sandbox *s, const struct sandbox *t)
{
    for (; t; t = t->parent)
        if (t == s)
            return true;
    return false;
}
