#define _DEFAULT_SOURCE

#include "gdb_jit.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#if defined(__x86_64__)
#include <cpuid.h>
#endif

JitDescriptor __jit_debug_descriptor = { 1, JIT_NOACTION, NULL, NULL };

static pthread_mutex_t descriptor_lock = PTHREAD_MUTEX_INITIALIZER;

NOINLINE __attribute__((used)) void
__jit_debug_register_code(void)
{
    __asm__ volatile("" ::: "memory");
}

void
jit_register(JitCodeEntry *entry)
{
    pthread_mutex_lock(&descriptor_lock);
    JitCodeEntry *first = __jit_debug_descriptor.first_entry;
    entry->next_entry = first;
    entry->prev_entry = NULL;
    if (first) {
        first->prev_entry = entry;
    }
    __jit_debug_descriptor.first_entry = entry;
    __jit_debug_descriptor.relevant_entry = entry;
    __jit_debug_descriptor.action_flag = JIT_REGISTER_FN;
    __jit_debug_register_code();
    pthread_mutex_unlock(&descriptor_lock);
}

void
jit_unregister(JitCodeEntry *entry)
{
    pthread_mutex_lock(&descriptor_lock);
    JitCodeEntry *prev = entry->prev_entry;
    JitCodeEntry *next = entry->next_entry;
    if (prev) {
        prev->next_entry = next;
    } else {
        __jit_debug_descriptor.first_entry = next;
    }
    if (next) {
        next->prev_entry = prev;
    }
    __jit_debug_descriptor.relevant_entry = entry;
    __jit_debug_descriptor.action_flag = JIT_UNREGISTER_FN;
    __jit_debug_register_code();
    pthread_mutex_unlock(&descriptor_lock);
}

bool
debugger_attached(void)
{
#ifdef __APPLE__
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
    struct kinfo_proc info;
    size_t size = sizeof info;
    memset(&info, 0, sizeof info);
    return sysctl(mib, 4, &info, &size, NULL, 0) == 0 && (info.kp_proc.p_flag & P_TRACED);
#else
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) {
        return false;
    }
    char line[256];
    long tracer = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "TracerPid:", 10) == 0) {
            tracer = strtol(line + 10, NULL, 10);
            break;
        }
    }
    fclose(f);
    return tracer != 0;
#endif
}

u32
cpu_features(void)
{
#if defined(__x86_64__)
    u32 a, b, c, d;
    u32 features = 0;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) {
        features |= (b >> 3 & 1) * CPU_BMI1 | (b >> 8 & 1) * CPU_BMI2;
    }
    if (__get_cpuid(0x80000001, &a, &b, &c, &d)) {
        features |= (c >> 5 & 1) * CPU_LZCNT;
    }
    if (__get_cpuid(1, &a, &b, &c, &d) && (c >> 27 & 1) && (c >> 28 & 1)) {
        u32 lo, hi;
        __asm__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
        features |= (lo & 6) == 6 ? CPU_AVX : 0;
    }
    return features;
#else
    return 0;
#endif
}

typedef struct
{
    pthread_t thread;
    void (*run)(u8 *);
    u8 *arg;
} Job;

static void *
run_job(void *arg)
{
    Job *job = arg;
    job->run(job->arg);
    return NULL;
}

void *
job_start(void (*run)(u8 *), u8 *arg)
{
    Job *job = malloc(sizeof *job);
    job->run = run;
    job->arg = arg;
    if (pthread_create(&job->thread, NULL, run_job, job) != 0) {
        run(arg);
        free(job);
        return NULL;
    }
    return job;
}

void
job_wait(void *arg)
{
    Job *job = arg;
    pthread_join(job->thread, NULL);
    free(job);
}

int
call_main(int (*main)(int, char **), int argc, char **argv)
{
    return main(argc, argv);
}
