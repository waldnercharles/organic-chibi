#ifndef CHIBI_EXTERN_H
#define CHIBI_EXTERN_H

#include "common.h"

#include <dirent.h>
#include <signal.h>
#include <stddef.h>

typedef struct dirent FolderEntry;
typedef struct sigaction SignalAction;
typedef stack_t SignalStack;

#if defined(__APPLE__)
#include <sys/stat.h>
#include <sys/sysctl.h>

typedef struct timespec FileTime;
typedef struct stat FileStatus;

typedef struct
{
    u64 before[4];
    int p_flag;
    int after[153];
} ProcessStatus;

_Static_assert(sizeof(ProcessStatus) == sizeof(struct kinfo_proc) &&
                   offsetof(ProcessStatus, p_flag) == offsetof(struct kinfo_proc, kp_proc.p_flag),
               "ProcessStatus");
#else
#include <linux/stat.h>

typedef struct statx_timestamp FileTime;
typedef struct statx FileStatus;
#endif

#endif
