/* Stand-in for <sys/statvfs.h> (Settings > System info on the Luckfox Lume): no file system figures. */
#pragma once

struct statvfs {
    unsigned long f_frsize;
    unsigned long long f_blocks, f_bavail;
};

static inline int statvfs(const char *path, struct statvfs *out)
{
    (void)path;
    out->f_frsize = 4096;
    out->f_blocks = 0x1000000 / 4096 * 10; /* 160 MB */
    out->f_bavail = out->f_blocks / 3;
    return 0;
}
