#ifndef CHIBI_NATIVE_H
#define CHIBI_NATIVE_H

#include "check.h"
#include "symfile.h"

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

typedef struct
{
    u64 signature;
    u64 state[7];
} Mutex;

typedef struct
{
    u8 *memory;
    size_t size;
    u64 *entries;
    u64 *adapters;
    u32 nadapters;
    u8 *data;
    u8 *code;
    size_t code_size;
    u8 *globals;
    size_t globals_size;
    u8 *symfile;
    size_t symfile_size;
    JitCodeEntry *debugger;
    u64 writer;
    const char *error;
    u32 unloaded;
    GROWABLE(Symbol) symbols;
    GROWABLE(SymbolRow) rows;
} Native;

extern JitDescriptor __jit_debug_descriptor;

bool debugger_attached(void);
Mutex new_mutex(void);
u32 cpu_features(void);

bool native_begin(Native *n, const Checker *c, size_t code_size, bool executable);
void native_end(Native *n, size_t code_size);
void *native_entry(const Native *n, u32 decl);
void *native_export(const Native *n, u32 i);
void native_replace(Native *n, u32 decl, void *entry);
void native_describe(Native *n, u8 *symfile, size_t size);
void native_wait(Native *n);
void native_free(Native *n);

#endif
