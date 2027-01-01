#ifndef CHIBI_PARSER_H
#define CHIBI_PARSER_H

#include "../../build/kinds.h"
#include "arena.h"
#include "lexer.h"

#include <stdio.h>

#define CHIBI_NODE_NAME(name, ...) name,
typedef enum
{
    NODE_NONE,
    CHIBI_NODES(CHIBI_NODE_NAME, CHIBI_NODE_NAME, CHIBI_NODE_NAME, CHIBI_NODE_NAME, CHIBI_NODE_NAME, CHIBI_NODE_NAME, CHIBI_NODE_NAME)
} NodeKind;

enum
{
    NNODES = 1 CHIBI_NODES(CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT),
    NMARKERS = 0 CHIBI_NODES(CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_COUNT),
    NODE_FIRST_MARKER = NNODES - NMARKERS,
};

#define CHIBI_MARKER_LAST(name)                                                \
    static_assert(name >= NODE_FIRST_MARKER, "markers are the last node kinds");
CHIBI_NODES(CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP, CHIBI_MARKER_LAST)

typedef struct
{
    u8 *kinds;
    u32 *tokens;
    u32 *top_ends;
} Nodes;

#define PARSER_MAX_DEPTH 256

typedef struct
{
    Tokens tokens;
    int pos;
    int end;
    int depth;
    int brackets;
    bool in_arm;
    Nodes out;
    int count;
    int top_count;
    int pending;
    int kept;
    int quoting;
    const char *error;
    u32 error_pos;
    int operand_types;
    bool dollar_params;
    bool growable;
    u8 names;
    u32 imports;
    int unnamed_param;
    bool in_pattern;
    int arrow;
    int type_end;
} Parser;

int parser_parse(Parser *p, Tokens tokens, int ntokens, Nodes out);

void parser_print_error(FILE *out, const Parser *p, const char *path, const char *src);

Nodes parser_alloc_nodes(Arena *arena, int ntokens);

void parser_dump(FILE *out, Arena *scratch, const char *src, Tokens tokens, Nodes nodes, int n);

#endif
