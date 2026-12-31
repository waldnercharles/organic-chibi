#ifndef CHIBI_EXTERN_H
#define CHIBI_EXTERN_H

#include <dirent.h>
#include <signal.h>

typedef struct dirent FolderEntry;
typedef struct sigaction SignalAction;
typedef stack_t SignalStack;

#if defined(__APPLE__)
#include <sys/stat.h>

typedef struct timespec FileTime;
typedef struct stat FileStatus;
#else
#include <linux/stat.h>

typedef struct statx_timestamp FileTime;
typedef struct statx FileStatus;
#endif

#endif
