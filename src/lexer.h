#ifndef CHIBI_LEXER_H
#define CHIBI_LEXER_H

#include "../build/kinds.h"
#include "common.h"
#include "names.h"

#include <stdio.h>

#define CHIBI_TOKEN_NAME(name, ...) name,
typedef enum
{
    CHIBI_TOKENS(CHIBI_TOKEN_NAME, CHIBI_TOKEN_NAME, CHIBI_TOKEN_NAME, CHIBI_TOKEN_NAME, CHIBI_TOKEN_NAME)
} TokenKind;

#define CHIBI_SKIP(...)
#define CHIBI_COUNT(...) +1

enum
{
    NKINDS = 0 CHIBI_TOKENS(CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT, CHIBI_COUNT),
    NKEYWORDS = 0 CHIBI_TOKENS(CHIBI_SKIP, CHIBI_COUNT, CHIBI_SKIP, CHIBI_SKIP, CHIBI_SKIP),
};

#define CHIBI_BUILTIN_NAME_ID(name, text) name,
typedef enum
{
    NAME_LAST_KEYWORD = NKEYWORDS,
    CHIBI_BUILTIN_NAMES(CHIBI_BUILTIN_NAME_ID, CHIBI_BUILTIN_NAME_ID)
} BuiltinName;

enum
{
    NBUILTIN_TYPES = 0 CHIBI_BUILTIN_NAMES(CHIBI_COUNT, CHIBI_SKIP),
    NFIXED_NAMES = NKEYWORDS CHIBI_BUILTIN_NAMES(CHIBI_COUNT, CHIBI_COUNT),
};

static inline bool
lexer_kind_has_id(TokenKind kind)
{
    return kind == TK_IDENT || (kind >= TK_IF && kind < TK_IF + NKEYWORDS);
}

typedef struct
{
    u8 *kinds;
    u32 *starts;
    u32 *ids;
    u64 *line_starts;
} Tokens;

typedef struct
{
    Names names; // NOTE: This doesn't own its strings.
    const char *error;
    u32 error_pos;
} Lexer;

void lexer_init(Lexer *lx, Arena *arena, size_t total_source_bytes);

// Every source must be followed by this many zero bytes.
#define LEXER_SOURCE_PADDING 256
#define LEXER_MAX_SOURCE ((size_t)INT32_MAX - LEXER_SOURCE_PADDING)

// Returns the token count, including TK_EOF. out needs lexer_max_tokens(len)
// tokens. On an error it returns 0 and sets error and error_pos.
int lexer_tokenize(Lexer *lx, const char *src, Tokens out);

void print_error_at(FILE *out, const char *path, const char *src, u32 pos, const char *msg);

void lexer_print_error(FILE *out, const Lexer *lx, const char *path, const char *src);

size_t lexer_max_tokens(size_t len);

size_t lexer_line_words(size_t len);

Tokens lexer_alloc_tokens(Arena *arena, size_t len);

u32 lexer_token_length(const char *src, TokenKind kind, u32 start);

bool lexer_token_starts_line(Tokens t, int i);

const char *lexer_kind_name(TokenKind k);

void lexer_dump(FILE *out, const char *src, Tokens tokens, int n);

#endif
