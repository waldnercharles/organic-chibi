#ifndef CHIBI_CHECK_H
#define CHIBI_CHECK_H

#include "../../build/kinds.h"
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
    u8 names;
    bool broken;
    bool own;
    u32 imports;
    u32 package;
    u32 first_import;
    u32 nimports;
    const u32 *quote_ends;
    int64_t quote_ends_len;
    u32 place;
} ParsedFile;

typedef struct
{
    u32 name;
    u32 path;
    const char *folder;
    int64_t folder_len;
    const char *place;
    int64_t place_len;
    u32 first;
    u32 count;
    u32 named;
    u32 first_block;
    u32 nblocks;
    u32 context;
    u32 field;
    bool temp;
    u64 declares[NFIXED_NAMES / 64 + 1];
} Package;

typedef struct
{
    u32 name;
    u32 package;
    u32 file;
    u32 token;
    u32 inside;
    u32 hidden_from;
    u32 hidden_to;
    u32 std;
    bool public;
} Import;

typedef struct
{
    u32 file;
    u32 token;
    u32 type;
    u32 written;
    u32 decl;
    u32 placing;
    u32 name;
} Dotted;

typedef struct
{
    u32 name;
    u32 next;
} MethodSet;

typedef struct
{
    u32 type;
    u32 file;
    u32 token;
    u16 not_c;
} AskedOfC;

typedef struct
{
    u32 object;
    u32 decl;
} WritableObject;

typedef struct
{
    u64 newlines;
    u32 before;
} LineBlock;

typedef struct
{
    GROWABLE(LineBlock) blocks;
    u32 total;
} LineStarts;

typedef struct
{
    bool traced;
    u32 file;
    u32 place;
    u32 report;
    u32 pass;
    u32 skip;
    u32 turn;
    u32 take;
    u32 leave;
    u32 end;
    u32 named;
    u32 name;
    GROWABLE(u32) paths;
    GROWABLE(LineStarts) lines;
    GROWABLE(u32) handlers;
} Failures;

typedef struct
{
    u32 start;
    u32 end;
    int32_t value;
    int32_t width;
    int32_t digits;
    u8 kind;
    u8 side;
    bool zeros;
} TextMark;

typedef struct
{
    u32 type;
    u32 token;
} GivenValue;

typedef struct
{
    u32 decl;
    u32 param;
    u32 file;
    u32 token;
    struct { u32 type; u32 ref; } text;
    u32 first;
    u32 count;
} TextCall;

typedef struct
{
    u32 from;
    u32 from_param;
    u32 to;
    u32 to_param;
    u32 next;
} TextEdge;

typedef struct
{
    u32 files[3];
    u32 decls[7];
    u32 marked[7];
    GROWABLE(TextMark) marks;
    GROWABLE(GivenValue) values;
    GROWABLE(TextCall) calls;
    GROWABLE(TextEdge) edges;
} Printing;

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
    DECL_TAGGED,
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
    PHASE_WAITING,
    PHASE_RESOLVED,
    PHASE_CHECKED,
    PHASE_TRIED,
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
    u16 kind;
    u16 depth;
    u32 cause;
    u32 copy;
    u32 guess;
    u32 placed;
    u32 decl;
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
    u32 decl;
    u32 generic;
    u32 args;
    u32 nargs;
    u32 file;
    u32 token;
    u32 place;
    u32 copy;
} Instance;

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
    u32 decl;
    u32 maker;
    u32 file;
    u32 token;
    u32 copy;
    u32 next;
    bool called;
    bool loud;
} Waiting;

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
    bool lent;
    bool anchored;
} Capture;

typedef struct
{
    Operand value;
    u32 token;
    u32 name;
} Receiver;

typedef struct
{
    u32 hash;
    u32 id;
} IndexSlot;

typedef struct
{
    IndexSlot *slots;
    u32 mask;
    u32 count;
} HashIndex;

typedef struct
{
    u64 at;
    u64 size;
    u32 decl;
    u32 run;
} EvalPlace;

typedef struct
{
    u32 name;
    u32 text;
    u32 spelling;
    u32 visible;
    u32 fallback;
    u32 member;
    u32 reason;
    u32 decl;
    u32 alias;
    u32 nilable;
    u8 stub;
    u8 opaque;
    u8 kind;
    bool changed;
    bool tag;
    bool unshared;
    bool noreturn;
} CItem;

typedef struct
{
    u32 file;
    u32 token;
    u32 path;
    u32 prefix;
    u32 nprefixes;
    u32 rename;
    u32 name;
    u32 dir;
    u32 source;
    u32 key;
    u32 function;
    u8 naming;
    bool whole;
    GROWABLE(CItem) items;
    u8 *packed;
    u64 mapped;
} CImport;

typedef struct
{
    Operand base;
    u32 pointer;
    u32 index;
    u32 held;
    u32 index_type;
    u32 type;
} SoaElem;

typedef struct
{
    u32 name;
    u64 previous;
} Binding;

typedef struct
{
    u32 name;
    u32 previous;
} LocalUses;

typedef struct
{
    u32 first;
    u32 second;
} Pair;

typedef struct
{
    u32 offset;
    u32 length;
} StringSpan;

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
    u32 value;
    u32 first;
    u32 last;
} Untyped;

typedef struct
{
    u32 first;
    u32 past;
    u32 file;
} SlotFile;

typedef struct
{
    Operand value;
    u32 owner;
    u32 node;
} LocalConst;

typedef struct
{
    u32 place;
    u32 decl;
    u32 around;
    u32 carrier;
    u32 file;
    u32 token;
    bool named;
} FnLiteral;

typedef struct
{
    u32 file;
    u32 begin;
    u32 end;
    u32 placing;
    u32 depth;
} NodeRange;

typedef struct
{
    u32 file;
    u32 node;
} NameUse;

typedef struct
{
    u32 name;
    u32 type;
    u8 mode;
    u8 binding;
    bool pointer;
    bool owned;
    bool assigns;
    u32 decl;
    u32 owner;
    u32 slot;
    u32 copy;
    u32 listed;
    u32 file;
    u32 token;
} OuterLocal;

typedef struct
{
    u32 name;
    u32 previous;
    u32 uses;
    u32 literal;
    u32 changes;
    u32 local;
} OuterName;

typedef struct
{
    u32 owner;
    u32 slot;
    bool pointer;
    bool owned;
    bool assigns;
} OuterPlace;

typedef struct
{
    IrOp op;
    u32 slot;
    u32 length;
} PathStep;

typedef struct
{
    u32 decl;
    u32 first;
    u32 count;
    u32 args;
    u32 nargs;
    u32 type;
} Carrier;

typedef struct
{
    u32 gen;
    u32 node;
    Operand value;
    Operand index;
    u32 parent;
    u32 code;
    u32 depth;
    u32 name;
    u32 place;
} ForCopy;

typedef struct
{
    u32 file;
    u32 token;
    u32 guard;
} HeldImport;

typedef struct
{
    u32 first;
    u32 end;
    u32 token;
} SymbolRange;

typedef struct
{
    Operand base;
    u32 type;
    u8 lanes[4];
} LanePick;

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
    u32 decl;
    u32 home;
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
    u32 noted;
    u32 outer;
    u32 low;
    u32 high;
} CodeValue;

typedef struct
{
    u32 file;
    u32 token;
    u32 last;
    u32 code;
    u32 place;
    u32 owner;
} Site;

typedef struct
{
    u32 file;
    u32 token;
    u32 high;
    u32 outer;
    u32 next;
} Place;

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
    bool lent;
    bool dispatch;
    bool before;
    bool refused;
    bool continued;
    bool fails;
    u32 label;
    u32 type;
    u32 marker;
    u32 facts;
    u32 defers;
    Peers peers;
    u32 paths;
    u32 start;
    u32 slots;
    u32 outer;
    u32 entered;
    u32 nentered;
    u32 broken_at;
    u32 continued_at;
    u32 marks;
    bool nothing;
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
    u32 slot;
    u32 token;
} DeferDrop;

typedef struct
{
    u32 at;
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
    u32 drops;
    u32 ndrops;
    u32 name;
    u32 outer_slots;
    bool open;
    bool dead;
    bool ends;
    bool catches;
    u32 change;
    u32 marks;
    u32 first_mark;
    u32 nmarks;
} Defer;

typedef struct
{
    u32 slot;
    u32 before;
    u32 op;
    u32 calls;
    u32 file;
    u32 token;
    u32 errors;
    bool used;
} ContextChange;

typedef struct
{
    u32 name;
    u32 decl;
    u32 node;
    u32 first_const;
    u32 nconsts;
} ContextStart;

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
    u32 from;
    u32 to;
    u32 code;
} SetFit;

typedef struct
{
    u32 set;
    u32 cases;
} SetSwitch;

typedef struct
{
    u8 tag;
    union
    {
        SetFit fit;
        SetSwitch lists_all;
        u32 catch_runs;
    };
} SetRule;

typedef struct
{
    u32 file;
    u32 token;
    SetRule rule;
    u32 place;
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
    u32 paths;
    u32 tagged;
    Operand whole;
    u32 kept;
    u32 cell;
    u32 binding;
    u32 valueless;
    bool by_pointer;
    u32 bound;
    u32 bound_weight;
    u32 bound_from;
    u32 bound_to;
} Switch;

typedef struct
{
    u32 fact;
    u32 join;
} PathFact;

typedef struct
{
    u32 file;
    u32 token;
    u32 name;
} HoleName;

typedef GROWABLE(u8) PlacedKinds;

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
    bool names_lost;
    bool narrowing_lost;
    u32 fixed_ops;
    u32 facts;
    u32 tests;
    u32 local_uses;
    u32 code_slot;
    u32 narrowed;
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
    u32 round;
    u32 paths;
    u8 *kinds;
    u32 placed_label;
    u32 ncells;
    u32 known;
    u32 loads;
    u32 dropped;
    u32 entered;
    u32 trusts;
    u32 outer_slots;
    u32 loop;
    bool exposes;
    u8 filling;
    bool passes;
    u32 nliterals;
    u32 placing;
    u32 outer_names;
    u32 lent;
    bool noted;
    bool evaluated;
    u32 shadows;
    u32 context;
    u32 lasting;
    u32 marks;
    u32 late;
    u32 trusted;
    bool rewritten;
    u32 passed;
    u32 casts;
    u32 places;
    u32 handlers;
    u32 tail;
    u32 tail_token;
    u32 tails;
    bool stops;
    bool conditions;
} Body;

#define CELL_HEADS 1024

typedef struct
{
    u8 kind;
    u8 op;
    u8 ended_by;
    bool loose;
    bool outside;
    bool reads_outside;
    bool known;
    bool sure;
    u32 loads;
    u32 type;
    u32 a;
    u32 b;
    u32 head;
    u32 before;
    u32 live;
    u32 kept;
    u32 kept_below;
    u32 ended;
    u32 ended_file;
    u32 ended_token;
    u32 exposed;
    u32 exposed_file;
    u32 exposed_token;
    u32 judged;
    u32 trusts;
    u32 lost;
    u32 ended_at;
    u32 ended_paths[3];
    u32 watch;
    bool lasting;
    bool hands;
    u32 route;
    u32 member;
    u32 relied;
    u32 given;
    u32 giver;
} Cell;

typedef struct
{
    u32 at;
    u32 cell;
    u32 file;
    u32 token;
    u32 copy;
    u8 kind;
    u8 by;
    u32 place;
} Mark;

typedef struct
{
    u32 type;
    u32 step;
    u8 by;
    u32 next;
} Target;

typedef struct
{
    u32 shown;
    u32 first;
    u32 count;
    u32 from;
    u32 to;
    u32 cast_file;
    u32 cast_token;
} Watch;

typedef struct
{
    u32 decl;
    u32 first;
    u32 count;
    u32 marks;
    u32 nmarks;
} WatchedBody;

typedef struct
{
    u32 whole;
    u32 inside;
} Covered;

typedef struct
{
    u32 decl;
    u32 type;
    u32 file;
    u32 token;
} Erased;

typedef struct
{
    GROWABLE(Target) targets;
    HashIndex index;
    GROWABLE(u32) parts;
    GROWABLE(Watch) places;
    GROWABLE(Mark) marks;
    GROWABLE(WatchedBody) bodies;
    GROWABLE(Covered) covered;
    u32 ncasts;
    GROWABLE(Erased) erased;
} Watched;

typedef struct
{
    u32 type;
    u32 file;
    u32 token;
    bool erases;
} Cast;

typedef struct
{
    u32 part;
    u32 next;
} Trust;

typedef struct
{
    u32 cell;
    bool sure;
    bool lost;
} Entered;

typedef struct
{
    u32 op;
    u32 owner;
    u32 mark;
    bool tested;
} Unsure;

typedef struct
{
    u32 *name;
    u8 *kind;
    u32 *flags;
    u8 *phase;
    u8 *busy;
    u32 *file;
    u32 *first;
    u32 *root;
    u32 *type;
    u32 *value;
    u32 *members;
    u32 *member_count;
    u32 *body;
    u32 *func;
    u32 *guard;
    u32 *link;
    u32 *copy;
    u32 *extra;
    u32 *next;
    u8 *ending;
    int64_t len;
    int64_t cap;
    void *allocator;
} Decls;

typedef struct
{
    u8 *kind;
    bool *plain;
    bool *held;
    bool *apart;
    u32 *arg0;
    u64 *arg1;
    u32 *pointer;
    u32 *optional;
    u32 *slice;
    u32 *index;
    u32 *soa;
    u32 *outcome;
    int64_t len;
    int64_t cap;
    void *allocator;
} Types;

typedef struct
{
    u32 file;
    u32 part;
} NameHole;

typedef struct
{
    GROWABLE(u8) marks;
    GROWABLE(NameHole) holes;
    bool parses;
    bool parts;
} GeneratedNames;

typedef struct
{
    u32 gen;
    u32 next;
} Wait;

typedef struct
{
    GROWABLE(u32) queue;
    GROWABLE(u32) seen;
    GROWABLE(u32) locals;
    GROWABLE(u32) levels;
    GROWABLE(u32) pending;
    GROWABLE(u32) stalled;
    GROWABLE(u32) waits;
    GROWABLE(Wait) waiting;
    GROWABLE(u32) last_waiting;
    u32 first_new;
    u32 first_unknown;
    u32 search;
    u32 searches;
    u32 missing;
    bool placed;
} Uses;

typedef struct
{
    u32 file;
    u32 marker;
    u32 last;
    u32 last_token;
} FinishedItems;

typedef struct
{
    const Names *names;
    GROWABLE(const ParsedFile *) files;
    bool release_fast;
    bool target_read[NTARGETS];
    u32 target[NTARGETS];
    u32 target_types[NTARGETS];
    Decls decls;
    Types types;
    HashIndex type_index;
    struct
    {
        u64 *binding;
        u32 *decl;
        u32 *guarded;
        u32 *bound;
        u32 *error;
        u32 *local_uses;
        u32 *outer;
        int64_t len;
        int64_t cap;
        void *allocator;
    } named;
    GROWABLE(u32) imports;
    GROWABLE(Member) members;
    GROWABLE(Member) scratch;
    GROWABLE(u32) lists;
    Exacts exacts;
    GROWABLE(Diagnostic) diags;
    struct
    {
        Operand *operand;
        u32 *token;
        int64_t len;
        int64_t cap;
        void *allocator;
    } stack;
    GROWABLE(Unread) unread;
    u32 unread_done;
    GROWABLE(Pair) pairs;
    GROWABLE(StringSpan) strings;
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
    GROWABLE(Binding) scope;
    GROWABLE(Loop) loops;
    GROWABLE(Break) breaks;
    GROWABLE(Defer) defers;
    IrCode defer_code;
    GROWABLE(u8) openers;
    GROWABLE(CaseRange) cases;
    GROWABLE(Switch) switches;
    GROWABLE(u32) facts;
    GROWABLE(u32) tests;
    GROWABLE(LocalUses) local_uses;
    u64 *member_keys;
    u32 *member_slots;
    u32 member_mask;
    u32 member_count;
    HashIndex tuple_index;
    HashIndex set_index;
    GROWABLE(SetVar) set_vars;
    GROWABLE(SetInput) set_inputs;
    GROWABLE(SetCheck) set_checks;
    u32 zeroed;
    u32 zeroed_align;
    GROWABLE(EntryItem) entry_items;
    u32 entry_tail;
    u32 nentry_code;
    u32 entry;
    u32 args;
    GROWABLE(u32) error_names;
    GROWABLE(BitPlace) bit_places;
    GROWABLE(u64) branches;
    GROWABLE(HeldImport) held_imports;
    GROWABLE(LocalConst) local_consts;
    GROWABLE(ForCopy) copies;
    GROWABLE(u32) gens;
    u32 gens_done;
    GROWABLE(CodeValue) codes;
    GROWABLE(CodeEntry) code_entries;
    GROWABLE(CodeOpen) code_opens;
    GROWABLE(CodeEntry) code_stack;
    GROWABLE(u8) code_text;
    u32 placing;
    u32 place_depth;
    u32 quotes;
    GROWABLE(SlotFile) slot_files;
    u32 callbacks[16];
    u32 meta_types[2];
    GROWABLE(GenericArg) generic_args;
    GROWABLE(Instance) instances;
    HashIndex instance_index;
    u32 generic_fn;
    GROWABLE(TypeSite) type_sites;
    GROWABLE(Capture) captures;
    GROWABLE(Receiver) receivers;
    GROWABLE(SoaElem) soa_elems;
    GROWABLE(u32) soa_pending;
    u32 nsoa_rows;
    u64 layout_mask;
    u32 runtime_file;
    u32 array_methods[26];
    HashIndex growable_index;
    u32 array_helpers[9];
    GROWABLE(CImport) c_imports;
    Operand c_member;
    bool check_imports;
    u32 c_kind;
    u32 quiet_depth;
    u32 searching;
    u32 lost_to;
    bool blocked;
    GeneratedNames *generated;
    Uses uses;
    u64 unexplained;
    GROWABLE(u32) unchecked;
    bool endless;
    u32 rounds;
    FinishedItems finished[4];
    u32 nunnamed;
    GROWABLE(PathFact) paths;
    GROWABLE(DeferDrop) defer_drops;
    GROWABLE(Untyped) untyped;
    GROWABLE(u8) narrowed;
    GROWABLE(PlacedKinds) placed_kinds;
    GROWABLE(HoleName) hole_names;
    GROWABLE(Cell) cells;
    u32 cell_heads[CELL_HEADS];
    GROWABLE(u32) live;
    GROWABLE(Trust) trusts;
    GROWABLE(Entered) entered;
    Unsure unsure;
    u32 moment;
    u32 writing;
    GROWABLE(SymbolRange) symbols;
    GROWABLE(LanePick) picks;
    u32 c_math;
    u64 made_fallbacks;
    bool makes_c;
    GROWABLE(FnLiteral) literals;
    GROWABLE(NodeRange) ranges;
    GROWABLE(NameUse) name_uses;
    GROWABLE(OuterLocal) outer_locals;
    GROWABLE(OuterName) outer_names;
    GROWABLE(OuterPlace) outer_places;
    GROWABLE(u32) lent;
    GROWABLE(Carrier) carriers;
    GROWABLE(u32) carried;
    GROWABLE(PathStep) path;
    u32 sort;
    bool splits_all;
    GROWABLE(u32) context_blocks;
    u32 context;
    bool context_lost;
    GROWABLE(ContextChange) contexts;
    bool changes_context;
    u32 allocator;
    u32 kept_allocator;
    u32 allocator_methods[5];
    GROWABLE(u32) taken;
    GROWABLE(u32) lasting;
    GROWABLE(Mark) marks;
    GROWABLE(Mark) defer_marks;
    Watched watched;
    GROWABLE(u32) lost;
    GROWABLE(Cast) casts;
    u32 arena;
    u32 arena_methods[8];
    GROWABLE(EvalPlace) eval_shown;
    GROWABLE(EvalPlace) eval_hidden;
    HashIndex eval_place_index;
    int64_t eval_made;
    u32 eval_runs;
    bool names_globals;
    GROWABLE(ContextStart) context_starts;
    GROWABLE(LocalConst) start_consts;
    bool globals_placed;
    bool casts_functions;
    bool named_temp;
    u32 temp_block;
    u32 kept_temp;
    GROWABLE(u32) thread_entries;
    HashIndex member_tags;
    GROWABLE(uint64_t) type_ids;
    HashIndex typed_ids;
    u32 twins[2];
    u32 any;
    u32 any_type;
    GROWABLE(u32) given;
    GROWABLE(uint64_t) passed;
    GROWABLE(Package) packages;
    GROWABLE(Import) imported;
    GROWABLE(u32) name_map;
    Dotted dotted;
    GROWABLE(MethodSet) method_sets;
    GROWABLE(u32) first_sets;
    u32 split_context;
    u32 temp_name;
    u32 reader;
    GROWABLE(AskedOfC) asked_of_c;
    GROWABLE(u64) dead_imports;
    u32 entry_ret;
    Failures failures;
    GROWABLE(WritableObject) writable;
    Printing printing;
    u32 any_functions;
    u32 failed_tries;
    GROWABLE(u32) c_variables;
    HashIndex c_variable_index;
    bool unstarted;
    GROWABLE(Waiting) waiting;
    GROWABLE(u32) tried;
    GROWABLE(void *) eval_maps;
    GROWABLE(u8) struct_bits;
    GROWABLE(u32) dead_parts;
    u32 guesses;
    GROWABLE(Site) sites;
    GROWABLE(Place) places;
    GROWABLE(u32) part_twins;
    u32 void_struct;
    GROWABLE(u64) relied;
} Checker;

bool check_is_flag_optional(const Checker *c, u32 type);

bool check_fails_apart(const Checker *c, u32 type);

bool check_is_error_pair(const Checker *c, u32 type);

u32 check_error_union_first(const Checker *c, u32 type);

u32 check_top_bits_type(const Checker *c, u32 vector);

void check_init(Checker *c, const Names *names, const ParsedFile *files, u32 nfiles);

bool check_target(Checker *c, u32 k, const char *text, u32 len);

void check_as_written(Checker *c);

void check_package(Checker *c);

void check_print_diagnostics(FILE *out, const Checker *c);

void check_dump(FILE *out, const Checker *c);

void check_dump_ir(FILE *out, const Checker *c);

u64 check_type_size(const Checker *c, u32 type);

u32 check_type_align(const Checker *c, u32 type);

u64 check_field_offset(const Checker *c, u32 field);

u64 check_member_offset(const Checker *c, u32 decl, u32 member);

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
