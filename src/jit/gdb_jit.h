#ifndef CHIBI_GDB_JIT_H
#define CHIBI_GDB_JIT_H

#include <stdbool.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

enum
{
    JIT_NOACTION = 0,
    JIT_REGISTER_FN = 1,
    JIT_UNREGISTER_FN = 2,
};

typedef struct JitCodeEntry
{
    struct JitCodeEntry *next_entry;
    struct JitCodeEntry *prev_entry;
    const u8 *symfile_addr;
    u64 symfile_size;
} JitCodeEntry;

typedef struct
{
    u32 version;
    u32 action_flag;
    JitCodeEntry *relevant_entry;
    JitCodeEntry *first_entry;
} JitDescriptor;

enum
{
    CPU_BMI1 = 1,
    CPU_BMI2 = 2,
    CPU_LZCNT = 4,
    CPU_AVX = 8,
};

extern JitDescriptor __jit_debug_descriptor;

void __jit_debug_register_code(void);

void jit_register(JitCodeEntry *entry);
void jit_unregister(JitCodeEntry *entry);
bool debugger_attached(void);
u32 cpu_features(void);
void *job_start(void (*run)(u8 *), u8 *arg);
void job_wait(void *job);

#endif
