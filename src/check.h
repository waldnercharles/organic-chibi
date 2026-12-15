#ifndef CHIBI_CHECK_H
#define CHIBI_CHECK_H

#include "../build/kinds.h"
#include "exact.h"
#include "ir.h"
#include "names.h"
#include "parser.h"

#include <stdio.h>

typedef struct
{
    const char *path;
    const char *src;
    Tokens tokens;
    Nodes nodes;
    u32 count;
    u32 top_count;
    bool entry;
    bool plain_signatures;
    bool growable;
} ParsedFile;

typedef enum
{
    TYPE_NONE,
    TYPE_VOID,
    TYPE_BOOL,
    TYPE_INT,
    TYPE_FLOAT,
    TYPE_UINTPTR,
    TYPE_ERROR,
    TYPE_TYPE,
    TYPE_UNTYPED_INT,
    TYPE_UNTYPED_FLOAT,
    TYPE_UNTYPED_STRING,
    TYPE_UNDEFINED,
    TYPE_INFERRED,
    TYPE_ENUM_LITERAL,
    TYPE_POINTER,
    TYPE_OPTIONAL,
    TYPE_ERROR_UNION,
    TYPE_SLICE,
    TYPE_ARRAY,
    TYPE_STRUCT,
    TYPE_VECTOR,
    TYPE_FN,
    TYPE_ENUM,
    TYPE_UNION,
    TYPE_MANY,
    TYPE_NIL,
    TYPE_PACKED,
    TYPE_CODE,
} TypeKind;

#define CHIBI_FIXED_TYPE_ID(id, kind, arg0, arg1, text) id,
enum
{
    TYPE_ID_NONE,
    CHIBI_FIXED_TYPES(CHIBI_FIXED_TYPE_ID) NFIXED_TYPES,
};

bool check_is_int128(u32 type);

typedef enum
{
    DECL_NONE,
    DECL_CONST,
    DECL_STRUCT,
    DECL_ENUM,
    DECL_UNION,
    DECL_FN,
    DECL_VAR,
} DeclKind;

enum
{
    NO_BODY = UINT32_MAX,
};

enum
{
    FN_C_CALL = 1ull << 32,
    FN_VARIADIC = 1ull << 33,
    FN_REST = 1ull << 34,
};

enum
{
    SET_VAR = 1ull << 32,
};

enum
{
    PHASE_NONE,
    PHASE_DECLARED,
    PHASE_RESOLVED,
    PHASE_CHECKED,
};

enum
{
    TARGET_OS,
    TARGET_ARCH,
    NTARGETS,
};

enum
{
#if defined(__APPLE__)
    TARGET_OS_HOST = NAME_MACOS,
#elif defined(_WIN32)
    TARGET_OS_HOST = NAME_WINDOWS,
#else
    TARGET_OS_HOST = NAME_LINUX,
#endif
#if defined(__aarch64__)
    TARGET_ARCH_HOST = NAME_ARM64,
#else
    TARGET_ARCH_HOST = NAME_X86_64,
#endif
};

#define CHIBI_DIAGNOSTIC_ID(name, text) name,
typedef enum
{
    CHIBI_DIAGNOSTICS(CHIBI_DIAGNOSTIC_ID) NDIAGNOSTICS,
} DiagnosticKind;

typedef struct
{
    u32 file;
    u32 token;
    u32 arg;
    u32 arg2;
    u32 origin_file;
    u32 origin_token;
    u32 name;
    u8 kind;
} Diagnostic;

enum
{
    MEMBER_NONE = 0xFFFFFFFEu,
    MEMBER_UNDEFINED = 0xFFFFFFFFu,
};

typedef struct
{
    u32 name;
    u32 type;
    u32 node;
    u32 value;
} Member;

typedef struct
{
    u64 value;
    u32 node;
    u32 kind;
} GenericArg;

typedef struct
{
    u64 hash;
    u32 decl;
    u32 generic;
    u32 args;
    u32 nargs;
    u32 file;
    u32 token;
} InstanceSlot;

typedef struct
{
    u32 file;
    u32 node;
    u32 end;
    u32 first;
    u32 count;
    u32 naming;
} TypeSite;

typedef struct
{
    u32 type;
    u32 ref;
} Operand;

typedef struct
{
    Operand value;
    u32 slot;
    u32 node;
    u32 type;
} Capture;

typedef struct
{
    Operand value;
    u32 token;
    u32 name;
} Receiver;

typedef struct
{
    u32 elem;
    u32 type;
} GrowableLink;

typedef struct
{
    u32 file;
    u32 token;
    u32 path;
    u32 prefix;
    u32 nprefixes;
    u32 name;
    u32 source;
    u32 key;
} CImport;

typedef struct
{
    Operand base;
    u32 pointer;
    u32 index;
    u32 held;
    u32 index_type;
    u32 type;
    u32 offset;
} SoaElem;

typedef struct
{
    SoaElem range;
    u32 elem;
} LoopAlias;

typedef struct
{
    u32 name;
    u64 previous;
} Binding;

typedef struct
{
    u32 first;
    u32 second;
} Pair;

typedef struct
{
    Operand container;
    u32 packed;
    u32 offset;
    u32 field;
} BitPlace;

typedef struct
{
    u32 first;
    u32 last;
    u32 type;
    u32 result;
} Peers;

typedef struct
{
    u32 at;
    Operand place;
    u32 block;
    u32 writes;
} Unread;

typedef struct
{
    Operand value;
    u32 owner;
    u32 node;
} LocalConst;

typedef struct
{
    u32 gen;
    u32 node;
    Operand value;
    Operand index;
    u32 parent;
    u32 code;
} ForCopy;

typedef struct
{
    u32 file;
    u32 token;
    u32 guard;
} HeldImport;

typedef struct
{
    u32 file;
    u32 begin;
    u32 end;
    u32 copy;
    u32 guard;
    u32 site;
    u32 gen;
    u32 next;
} EntryItem;

typedef struct
{
    u32 file;
    u32 begin;
    u32 end;
    u32 first_item;
    u32 nitems;
    u32 first;
    u32 count;
    u8 kind;
    bool parsed;
} CodeValue;

typedef struct
{
    u32 node;
    Operand value;
} CodeEntry;

typedef struct
{
    u32 open;
    u32 depth;
    u32 mark;
    CodeValue value;
} CodeOpen;

typedef struct
{
    u32 loop;
    u32 next;
    u32 slot;
    bool inclusive;
    bool broken;
    bool block;
    bool value;
    bool peer;
    bool dispatch;
    bool before;
    bool refused;
    bool continued;
    u32 label;
    u32 type;
    u32 marker;
    u32 facts;
    u32 defers;
    Peers peers;
} Loop;

typedef struct
{
    Operand value;
    u32 token;
    u32 exit;
    u32 next;
} Break;

typedef struct
{
    u32 at;
    u32 node;
    u32 origin;
    u32 first;
    u32 count;
    u32 first_line;
    u32 nlines;
    u32 facts;
    u32 tests;
    u32 scope;
    u32 lines;
    u32 marked;
    u32 last;
    u32 name;
    u32 file;
    bool open;
    bool reachable;
    bool ends;
    bool catches;
} Defer;

typedef struct
{
    u64 lo;
    u64 hi;
    u32 arm;
    u32 token;
} CaseRange;

typedef struct
{
    u32 type;
    u32 decl;
    u32 resolved;
} SetVar;

typedef struct
{
    u32 var;
    u32 from;
    u32 code;
    u32 file;
    u32 token;
    u32 minus;
} SetInput;

typedef struct
{
    u32 file;
    u32 token;
    u32 from;
    u32 to;
    u32 code;
    u32 cases;
    u8 kind;
} SetCheck;

typedef struct
{
    u32 at;
    u32 type;
    u32 token;
    u32 first_case;
    u32 arms;
    u32 default_arm;
    u32 default_token;
    u32 label;
    u32 loop;
    u32 facts;
    u32 node;
    u32 subject;
    u32 declared;
    u32 rest;
    bool value;
    bool before;
    bool reaches;
    bool skipped;
} Switch;

typedef struct
{
    IrCode *code;
    u32 first;
    u32 first_extra;
    u32 first_slot;
    u32 first_const;
    u32 first_line;
    u32 marked;
    u32 decl;
    u32 owner;
    u32 ret;
    Peers returns;
    u32 loops;
    u32 breaks;
    u32 defers;
    u32 depth;
    u32 calls;
    u32 blocks;
    u32 copies;
    u32 stack_args;
    u32 most_words;
    bool passes_memory;
    bool indirect;
    u32 fixed_ops;
    u32 facts;
    u32 tests;
    u32 addressed;
    u32 code_slot;
    u8 *narrowed;
    u32 narrowed_cap;
    bool reachable;
    bool returns_value;
    bool narrows;
    bool scanned;
    u32 dollar;
    u32 file;
    u32 home;
    u32 foreign_from;
    u32 points;
    u32 untyped;
    u32 untyped_lo;
    u32 untyped_hi;
} Body;

typedef struct
{
    u32 *names;
    u8 *kinds;
    u32 *flags;
    u8 *phases;
    u8 *busy;
    u32 *files;
    u32 *firsts;
    u32 *roots;
    u32 *types;
    u32 *values;
    u32 *members;
    u32 *member_counts;
    u32 *bodies;
    u32 *funcs;
    u32 *guards;
    u32 *links;
    u32 *copies;
    u32 *meta_fields;
    u32 *next;
    u32 count;
    u32 cap;
} Decls;

typedef struct
{
    u8 *kinds;
    u32 *arg0;
    u64 *arg1;
    u32 *pointers;
    u32 *optionals;
    u32 *slices;
    u32 *indexes;
    u32 *soas;
    u32 count;
    u32 cap;
    u32 *map;
    u32 map_mask;
    u32 map_count;
} Types;

typedef struct
{
    const Names *names;
    const ParsedFile *files;
    u32 nfiles;
    bool release_fast;
    bool target_read[NTARGETS];
    u32 target[NTARGETS];
    u32 target_types[NTARGETS];
    Decls decls;
    Types types;
    u32 *package_names;
    u32 *imports;
    u32 *bound;
    Member *members;
    u32 nmembers;
    u32 members_cap;
    Member *scratch;
    u32 nscratch;
    u32 scratch_cap;
    u32 *lists;
    u32 nlists;
    u32 lists_cap;
    Exacts exacts;
    Diagnostic *diags;
    u32 ndiags;
    u32 diags_cap;
    Operand *stack;
    u32 *stack_tokens;
    u32 sp;
    u32 stack_cap;
    Unread *unread;
    u32 nunread;
    u32 unread_cap;
    u32 unread_done;
    Pair *pairs;
    u32 npairs;
    u32 pairs_cap;
    u32 *string_offsets;
    u32 *string_lengths;
    u32 nstrings;
    u32 strings_cap;
    u32 *claims;
    u32 nclaims;
    Ir ir;
    IrCode *builders;
    u32 nbuilders;
    IrCode deferred;
    u32 flushed;
    u32 eval_copied;
    u32 eval_relocated;
    u64 eval_used;
    u64 eval_heap;
    u32 nbodies;
    Body body;
    u32 owners;
    u64 *bindings;
    Binding *scope;
    u32 nscope;
    u32 scope_cap;
    Loop *loops;
    u32 nloops;
    u32 loops_cap;
    Break *breaks;
    u32 nbreaks;
    u32 breaks_cap;
    Defer *defers;
    u32 ndefers;
    u32 defers_cap;
    IrCode defer_code;
    u8 *openers;
    u32 openers_cap;
    CaseRange *cases;
    u32 ncases;
    u32 cases_cap;
    Switch *switches;
    u32 nswitches;
    u32 switches_cap;
    u32 *facts;
    u32 nfacts;
    u32 facts_cap;
    u32 *tests;
    u32 ntests;
    u32 tests_cap;
    u32 *addressed;
    u32 naddressed;
    u32 addressed_cap;
    u64 *member_keys;
    u32 *member_slots;
    u32 member_mask;
    u32 member_count;
    u32 *tuple_map;
    u32 tuple_mask;
    u32 tuple_count;
    u32 *set_map;
    u32 set_mask;
    u32 set_count;
    SetVar *set_vars;
    u32 nset_vars;
    u32 set_vars_cap;
    SetInput *set_inputs;
    u32 nset_inputs;
    u32 set_inputs_cap;
    SetCheck *set_checks;
    u32 nset_checks;
    u32 set_checks_cap;
    u32 zeroed;
    u32 zeroed_align;
    EntryItem *entry_items;
    u32 nentry_items;
    u32 entry_items_cap;
    u32 entry_tail;
    u32 nentry_code;
    u32 entry;
    u32 args;
    u32 *error_refs;
    u32 *error_names;
    u32 nerrors;
    u32 errors_cap;
    BitPlace *bit_places;
    u32 nbit_places;
    u32 bit_places_cap;
    u64 *branches;
    u32 nbranches;
    u32 branches_cap;
    HeldImport *held_imports;
    u32 nheld_imports;
    u32 held_imports_cap;
    u32 *guarded;
    LocalConst *local_consts;
    u32 nlocal_consts;
    u32 local_consts_cap;
    u32 name_cap;
    ForCopy *copies;
    u32 ncopies;
    u32 copies_cap;
    u32 *gens;
    u32 ngens;
    u32 gens_cap;
    u32 gens_done;
    CodeValue *codes;
    u32 ncodes;
    u32 codes_cap;
    CodeEntry *code_entries;
    u32 ncode_entries;
    u32 code_entries_cap;
    CodeOpen *code_opens;
    u32 ncode_opens;
    u32 code_opens_cap;
    CodeEntry *code_stack;
    u32 ncode_stack;
    u32 code_stack_cap;
    u8 *code_text;
    u32 ncode_text;
    u32 code_text_cap;
    u32 placing;
    u32 place_depth;
    u32 quotes;
    u32 *slot_points;
    u32 nslot_points;
    u32 slot_points_cap;
    u32 files_cap;
    u32 callbacks[16];
    u32 meta_types[2];
    GenericArg *generic_args;
    u32 ngeneric_args;
    u32 generic_args_cap;
    InstanceSlot *instances;
    u32 ninstances;
    u32 instances_mask;
    u32 generic_fn;
    TypeSite *type_sites;
    u32 ntype_sites;
    u32 type_sites_cap;
    Capture *captures;
    u32 ncaptures;
    u32 captures_cap;
    Receiver *receivers;
    u32 nreceivers;
    u32 receivers_cap;
    SoaElem *soa_elems;
    u32 nsoa_elems;
    u32 soa_elems_cap;
    u32 *soa_pending;
    u32 nsoa_pending;
    u32 soa_pending_cap;
    u32 nsoa_rows;
    u64 layout_mask;
    u32 runtime_file;
    u32 array_methods[26];
    GrowableLink *growables;
    u32 growables_mask;
    u32 ngrowables;
    u32 array_literals[2];
    u32 array_clones[2];
    bool kept_growables;
    CImport *c_imports;
    u32 nc_imports;
    u32 c_imports_cap;
    Operand c_member;
    bool check_imports;
    LoopAlias *loop_aliases;
    u32 nloop_aliases;
    u32 loop_aliases_cap;
} Checker;

bool check_is_flag_optional(const Checker *c, u32 type);

bool check_is_error_pair(const Checker *c, u32 type);

u32 check_error_union_first(const Checker *c, u32 type);

u32 check_top_bits_type(const Checker *c, u32 vector);

void check_init(Checker *c, const Names *names, const ParsedFile *files, u32 nfiles);

bool check_target(Checker *c, u32 k, const char *text, u32 len);

void check_package(Checker *c);

void check_print_diagnostics(FILE *out, const Checker *c);

void check_dump(FILE *out, const Checker *c);

void check_dump_ir(FILE *out, const Checker *c);

u64 check_type_size(const Checker *c, u32 type);

u32 check_type_align(const Checker *c, u32 type);

u64 check_field_offset(const Checker *c, u32 field);

u64 check_member_offset(const Checker *c, u32 decl, u32 member);

typedef struct
{
    u64 *newlines;
    u32 *before;
    u32 count;
    u32 cap;
    u32 total;
} LineStarts;

u32 check_line(const Checker *c, LineStarts *l, u32 file, u32 token);

void check_free_lines(LineStarts *l);


u8 check_struct_regs(const Checker *c, u32 type);

enum
{
    FIRST_INT_ARG = 1,
    PLACE_APPLE = 1,
    PLACE_VARIADIC = 2,
    PLACE_STACK = 1u << 31,
};

typedef struct
{
    u32 ints;
    u32 floats;
    u32 stack;
} ArgCursor;

u32 check_place_arg(ArgCursor *at, u8 regs, u32 size, u32 align, u32 how);

void check_free(Checker *c);

#endif
