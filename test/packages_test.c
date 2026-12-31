#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE

#include "../src/common.h"
#include "../vendor/pico_unit/pico_unit.h"
#include "child.h"

#include <assert.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef CHIBI_TEST_CC
#define CHIBI_TEST_CC NULL
#endif

typedef struct
{
    const char *name;
    const char *command;
    int code;
    bool builds;
    const char *files;
    const char *want;
} Project;

static bool
write_files(const char *dir, const char *files)
{
    const char *at = files;
    while (*at) {
        const char *name = at + 3;
        const char *text = strchr(name, '\n') + 1;
        const char *end = strstr(text - 1, "\n-- ");
        at = end ? end + 1 : text + strlen(text);

        char path[160];
        size_t n = (size_t)snprintf(path, sizeof path, "%s/%.*s", dir, (int)(text - 1 - name), name);
        assert(n < sizeof path);
        for (char *slash = path + strlen(dir) + 1; (slash = strchr(slash, '/')); slash++) {
            *slash = '\0';
            mkdir(path, 0700);
            *slash = '/';
        }

        FILE *f = fopen(path, "w");
        if (!f) {
            return false;
        }
        fwrite(text, 1, (size_t)(at - text), f);
        if (fclose(f) != 0) {
            return false;
        }
    }
    return true;
}

static int
remove_entry(const char *path, const struct stat *, int, struct FTW *)
{
    return remove(path);
}

static bool
prints(const Project *p, const char *dir, const char *command, const char *program)
{
    char words[96];
    snprintf(words, sizeof words, "%s", command);
    char *argv[8] = { "chibi" };
    u32 n = 1;
    for (char *word = strtok(words, " "); word; word = strtok(NULL, " ")) {
        argv[n++] = word;
    }

    char out[4096];
    int status = child_run(dir, argv, CHILD_DRIVER, out, sizeof out);
    if (program && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        size_t len = strlen(out);
        status = child_run(dir, (char *[]){ (char *)program, NULL }, CHILD_PROGRAM, out + len, sizeof out - len);
    }

    int code = WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
    bool ok = code == p->code && strcmp(out, p->want) == 0;
    if (!ok) {
        fprintf(stderr, "packages test: %s: %s gave exit %d and\n%s  want exit %d and\n%s", p->name, command, code, out, p->code, p->want);
    }
    return ok;
}

static bool
all_run(const Project *projects, u32 n)
{
    bool ok = true;
    for (u32 i = 0; i < n; i++) {
        const Project *p = &projects[i];
        bool builds = strncmp(p->command, "build ", 6) == 0;
        if (builds && !CHIBI_TEST_CC) {
            continue;
        }

        char dir[] = "/tmp/chibi-p-XXXXXX";
        REQUIRE(mkdtemp(dir));
        ok = write_files(dir, p->files) && ok;
        ok = prints(p, dir, p->command, builds && p->code == 0 && strstr(p->command, "-o out") ? "./out" : NULL) && ok;
        if (p->builds && CHIBI_TEST_CC) {
            ok = prints(p, dir, "build -o out main.chibi", "./out") && ok;
        }
        nftw(dir, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    }
    return ok;
}

static const Project REFUSED[] = {
    { "private function", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.secret()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "fn secret() { }\n"
      "pub fn open_one() { }\n",
      "main.chibi:2:6: `secret` is private to the package `foes`; write `pub` before it at foes/a.chibi:2:4 to use it here\n" },
    { "unknown member", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.nothing()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn open_one() { }\n",
      "main.chibi:2:6: the package `foes` has no member `nothing`\n" },
    { "package as a value", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "x := foes\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn open_one() { }\n",
      "main.chibi:2:6: `foes` is a package, so it can't be used here\n" },
    { "missing folder", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- other.chibi\n"
      "x := 1\n",
      "main.chibi:1:8: there is no folder `foes`\n" },
    { "folder without sources", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/readme.txt\n"
      "nothing\n",
      "main.chibi:1:8: the folder `foes` has no `.chibi` files\n" },
    { "a file instead of a folder", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes.chibi\"\n"
      "foes.a()\n"
      "-- foes.chibi\n"
      "package foes\n"
      "pub fn a() { }\n",
      "main.chibi:1:8: `foes.chibi` isn't a folder; an import takes a folder, whose `.chibi` files form one package\n" },
    { "no package line", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "pub fn a() { }\n",
      "foes/a.chibi:1:1: this file needs `package foes` as its first line, because main.chibi:1:8 imports its folder\n" },
    { "no package line in one of two files", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n"
      "-- foes/b.chibi\n"
      "fn b() { }\n",
      "foes/b.chibi:1:1: this file needs `package foes` as its first line, because main.chibi:1:8 imports its folder\n" },
    { "two names in one folder", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n"
      "-- foes/b.chibi\n"
      "package friends\n"
      "fn b() { }\n",
      "foes/b.chibi:1:9: this file is in the package `friends`, but foes/a.chibi:1:9 says `foes`, and the files of a folder form one package\n" },
    { "top-level code in a package", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "extern fn puts(s: cstring) -> i32\n"
      "pub fn a() { }\n"
      "_ = puts(\"no\")\n",
      "foes/a.chibi:4:1: the program starts in `main.chibi`, so this file can't have code at its top level\n" },
    { "imported twice in one file", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n",
      "main.chibi:2:8: `foes` already names an import at main.chibi:1:8\n" },
    { "two packages with one name", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"x/foes\"\n"
      "import \"y/foes\"\n"
      "foes.a()\n"
      "-- x/foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n"
      "-- y/foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n",
      "main.chibi:2:8: `foes` already names an import at main.chibi:1:8\n" },
    { "clash with a declaration", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "fn foes() { }\n"
      "foes()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n",
      "main.chibi:1:8: `foes` is already declared at main.chibi:2:4\n" },
    { "syntax errors in two files", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a( { }\n"
      "-- foes/b.chibi\n"
      "package foes\n"
      "x := := 3\n",
      "foes/a.chibi:2:11: expected a parameter name\n"
      "foes/b.chibi:2:6: expected an expression\n" },
    { "the folder of the program", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \".\"\n"
      "main.a()\n"
      "-- other.chibi\n"
      "package main\n"
      "pub fn a() { }\n",
      "main.chibi:1:8: a program can't import its own folder; its files see each other when you run the folder, as in `chibi run .`\n" },
    { "the folder above", "run game/main.chibi", 1, false,
      "-- game/main.chibi\n"
      "import \"../lib\"\n"
      "lib.a()\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "import \"../game\"\n"
      "pub fn a() { game.b() }\n",
      "lib/a.chibi:2:8: a package can't import `game`, which holds the program itself; move what both need to a package of its own\n" },
    { "a name that is used in another file", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { bits.b() }\n"
      "-- foes/b.chibi\n"
      "package foes\n"
      "import \"../bits\"\n"
      "fn c() { bits.b() }\n"
      "-- bits/b.chibi\n"
      "package bits\n"
      "pub fn b() { }\n",
      "foes/a.chibi:2:14: unknown name `bits`\n" },
    { "private struct", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "fn hit(foe: *foes.Foe) { foe.hp -= 1 }\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "struct Foe { hp: int }\n",
      "main.chibi:2:19: `Foe` is private to the package `foes`; write `pub` before it at foes/a.chibi:2:8 to use it here\n" },
    { "private variable and constant", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "_ = foes.count + foes.MOST\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "count := 0\n"
      "const MOST := 3\n",
      "main.chibi:2:10: `count` is private to the package `foes`; write `pub` before it at foes/a.chibi:2:1 to use it here\n"
      "main.chibi:2:23: `MOST` is private to the package `foes`; write `pub` before it at foes/a.chibi:3:7 to use it here\n" },
    { "a condition with a constant of the program", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "const FANCY := true\n"
      "$if FANCY {\n"
      "    import \"foes\"\n"
      "}\n"
      "foes.a()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n",
      "" },
    { "an unused import", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "x := 1\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a() { }\n",
      "" },
    { "assignment to a constant of a package", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.MOST = 3\n"
      "foes.a = 3\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub const MOST := 4\n"
      "pub fn a() { }\n",
      "main.chibi:2:6: `MOST` is a constant, so it can't be assigned\n"
      "main.chibi:3:6: only a variable, a field, an element or `p.*` can be assigned to\n" },
    { "wrong argument to a function of a package", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.a(\"text\")\n"
      "foes.a()\n"
      "foe := foes.Foe.{ .hp = 1 }\n"
      "foe = 3\n"
      "foe = foes.b\n"
      "x: int = foe\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn a(n: int) { }\n"
      "pub fn b() { }\n"
      "pub struct Foe { hp: int }\n",
      "main.chibi:2:8: `untyped string` and `int` don't mix without a conversion\n"
      "main.chibi:3:6: wrong number of arguments: expected 1, found 0\n"
      "main.chibi:5:7: `untyped integer` and `foes.Foe` don't mix without a conversion\n"
      "main.chibi:6:12: `fn() -> void` and `foes.Foe` don't mix without a conversion\n"
      "main.chibi:7:10: `foes.Foe` and `int` don't mix without a conversion\n" },
    { "public import", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.bits.b()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub const bits := import \"../bits\"\n"
      "-- bits/a.chibi\n"
      "package bits\n"
      "pub fn b() { }\n",
      "" },
    { "import in a function", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "fn f() {\n"
      "    import \"foes\"\n"
      "}\n"
      "f()\n"
      "-- foes/a.chibi\n"
      "package foes\n",
      "main.chibi:2:12: an import belongs at the top level of a file, where it holds for the whole file\n" },
    { "imports made at compile time", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "fn quoted() -> code => $code { import \"foes\" }\n"
      "fn named() -> code => $code { const x := import \"foes\" }\n"
      "fn header() -> code => $code { const y := import \"math.h\" }\n"
      "fn built_in() -> code => $code { import \"std/bits\" }\n"
      "$quoted()\n"
      "$named()\n"
      "$header()\n"
      "$built_in()\n"
      "$(parse(\"import \\\"foes\\\"\"))\n"
      "$(parse(\"const z := import \\\"foes\\\"\"))\n"
      "$(parse(\"const b := import \\\"std/bits\\\"\"))\n"
      "$(parse(\"import \\\"foes.h\\\"\"))\n"
      "$for n in string.[\"a\"] { import \"std/bits\" }\n"
      "-- foes/a.chibi\n"
      "package foes\n",
      "main.chibi:1:39: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi:2:37: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi:3:38: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi:4:41: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi:13:33: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi-parse-12:1:8: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi-parse-11:1:7: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi-parse-10:1:7: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n"
      "main.chibi-parse-9:1:8: code made at compile time can't import anything, because imports are read before it runs; write the import in the file itself\n" },
    { "imports in a loop", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "$for n in string.[\"a\"] { import \"foes\" }\n"
      "$for n in string.[\"a\"] { const x := import \"foes.h\" }\n"
      "$for n in string.[\"a\"] { const b := import \"std/bits\" }\n"
      "$if sizeof(int) == 8 { const y := import \"foes.h\" }\n"
      "-- foes/a.chibi\n"
      "package foes\n",
      "main.chibi:1:33: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:2:32: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:3:32: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:4:30: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n" },
    { "a C header without a name", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"math.h\"\n",
      "main.chibi:1:8: an import of a C header needs a name, as in `const c := import \"math.h\"`\n" },
    { "mistakes in names of built-in packages", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "const c := import \"std/none\"\n"
      "const int := import \"std/bits\"\n"
      "pub const d := import \"std/bits\"\n"
      "const e := import \"std/bits\"\n"
      "const e := import \"std/simd\"\n",
      "main.chibi:1:19: no built-in package has the path \"std/none\"\n"
      "main.chibi:2:7: `int` is a builtin type name\n"
      "main.chibi:3:11: only the import of a folder can be public; a file that needs a package of `std/` imports it itself\n"
      "main.chibi:5:7: `e` already names an import at main.chibi:4:7\n" },
    { "uses of a named built-in package", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "const b := import \"std/bits\"\n"
      "const twice := import \"std/bits\"\n"
      "fn twice() {}\n"
      "fn f() {\n"
      "    x := b\n"
      "    y := b.nothing(1)\n"
      "    z := b.count_ones\n"
      "}\n",
      "main.chibi:2:7: `twice` is already declared at main.chibi:3:4\n"
      "main.chibi:5:10: `b` is a package, so it can't be used here\n"
      "main.chibi:6:12: the package `bits` has no member `nothing`\n"
      "main.chibi:7:12: `count_ones` is a function, so it can't be used here\n" },
    { "an import and a declaration of one name", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "import \"friends\"\n"
      "$if target_os == .linux { fn foes() {} }\n"
      "$for n in string.[\"friends\"] { fn $n() {} }\n"
      "x := foes.one()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn one() -> int => 1\n"
      "-- friends/a.chibi\n"
      "package friends\n",
      "main.chibi:1:8: `foes` is already declared at main.chibi:3:30\n" },
    { "a copy that is never nil gets a value of a package", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "\n"
      "fn hunt(foe: ?*foes.Foe) {\n"
      "    if foe == nil { return }\n"
      "    target := foe\n"
      "    target = foes.nearest()\n"
      "    target.hp = 3\n"
      "}\n"
      "\n"
      "hunt(nil)\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "\n"
      "pub struct Foe { hp: int }\n"
      "\n"
      "pub fn nearest() -> ?*Foe => nil\n",
      "main.chibi:6:19: `target` is never nil, because the value it got at 5:5 was already checked; declare it there as `target: ?*foes.Foe` to let it be nil\n" },
};

TEST_CASE(refuses_imports)
{
    REQUIRE(all_run(REFUSED, sizeof REFUSED / sizeof REFUSED[0]));
    return true;
}

static const Project NAMES[] = {
    { "everything a package can offer, under its own name and another", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "const f := import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn total(xs: []foes.Foe) -> int {\n"
      "    n := 0\n"
      "    for x in xs {\n"
      "        n += x.hp\n"
      "    }\n"
      "    return n\n"
      "}\n"
      "foe := foes.Foe.{ .hp = 3 }\n"
      "other: f.Foe = .{ .hp = 4, .kind = .big }\n"
      "maybe: ?*foes.Foe = &foe\n"
      "list: [..]foes.Foe\n"
      "list.push(foe)\n"
      "list.push(other)\n"
      "_ = say(\"%d %d %d\\n\", i32(total(list)), i32(foes.MAX), i32(f.MAX))\n"
      "foes.count += 2\n"
      "f.count += 1\n"
      "p := &foes.count\n"
      "p.* += 10\n"
      "_ = say(\"%d %d\\n\", i32(foes.count), i32(f.now()))\n"
      "switch other.kind {\n"
      "    foes.Kind.small => { _ = say(\"small\\n\") }\n"
      "    .big => { _ = say(\"big\\n\") }\n"
      "}\n"
      "sizes: [foes.MAX]u8\n"
      "_ = say(\"%d %d\\n\", i32(sizes.len), i32(sizeof(foes.Foe)))\n"
      "fn found(n: int) -> int {\n"
      "    r := foes.find(n) catch e => { return if e == foes.Bad.missing then -1 else -2 }\n"
      "    return r\n"
      "}\n"
      "r := found(9)\n"
      "_ = say(\"%d\\n\", i32(r))\n"
      "run: fn(n: int) -> int = foes.twice\n"
      "_ = say(\"%d %d\\n\", i32(run(4)), i32(f.apply(foes.twice, 8)))\n"
      "if maybe {\n"
      "    _ = say(\"%d\\n\", i32(maybe.hp))\n"
      "}\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub enum Kind { small, big }\n"
      "pub struct Foe { hp: int, kind: Kind }\n"
      "pub const MAX := 6\n"
      "pub count := 5\n"
      "pub const Bad := error.{ missing, late }\n"
      "pub fn now() -> int { return count }\n"
      "pub fn find(n: int) -> Bad!int { return if n > 5 then error.missing else n }\n"
      "pub fn twice(n: int) -> int { return 2 * n }\n"
      "pub fn apply(f: fn(n: int) -> int, n: int) -> int { return f(n) }\n",
      "7 6 6\n"
      "18 18\n"
      "big\n"
      "6 16\n"
      "-1\n"
      "8 16\n"
      "3\n" },
    { "generics of a package", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "const s := import \"stack\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Own { v: int }\n"
      "xs: s.Stack(int)\n"
      "xs.push(3)\n"
      "xs.push(4)\n"
      "_ = say(\"%d %d\\n\", i32(xs.top()), i32(s.top(&xs)))\n"
      "ys: s.Stack(Own)\n"
      "s.push(&ys, .{ 7 })\n"
      "_ = say(\"%d %d\\n\", i32(ys.top().v), i32(ys.count))\n"
      "_ = say(\"%d %g\\n\", i32(s.biggest(3, 9)), s.biggest(2.5, 1.5))\n"
      "const Pair := s.pair(int)\n"
      "p := Pair.{ 1, 2 }\n"
      "_ = say(\"%d %d\\n\", i32(p.a + p.b), i32(sizeof(s.pair(f32))))\n"
      "_ = say(\"%d\\n\", i32(s.sum(int.[ 1, 2, 3 ])))\n"
      "-- stack/a.chibi\n"
      "package stack\n"
      "const ROOM := 4\n"
      "pub struct Stack($T: type) { items: [ROOM]T, count: int }\n"
      "pub fn push(s: *Stack($T), v: T) { grow(s); s.items[s.count - 1] = v }\n"
      "pub fn top(s: *Stack($T)) -> T { return s.items[s.count - 1] }\n"
      "fn grow(s: *Stack($T)) { s.count += 1 }\n"
      "pub fn biggest(a: $T, b: T) -> T { return if a > b then a else b }\n"
      "pub fn pair($T: type) -> type { return struct { a: T, b: T } }\n"
      "pub fn sum(xs: []$T) -> T {\n"
      "    n: T = 0\n"
      "    for x in xs { n += x }\n"
      "    return n\n"
      "}\n",
      "4 4\n"
      "7 1\n"
      "9 2.5\n"
      "3 8\n"
      "6\n" },
    { "locals and fields named like an import", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Room { foes: int }\n"
      "fn count(foes: []int) -> int { return foes.len }\n"
      "fn sum(xs: []int) -> int {\n"
      "    n := foes.one()\n"
      "    for foes in xs { n += foes }\n"
      "    n += foes.one()\n"
      "    {\n"
      "        foes := Room.{ 100 }\n"
      "        n += foes.foes\n"
      "    }\n"
      "    return n + foes.one()\n"
      "}\n"
      "fn caught() -> int {\n"
      "    n := foes.fail() catch foes => { return int(foes == error.bad) }\n"
      "    return n + foes.one()\n"
      "}\n"
      "room := Room.{ .foes = 5 }\n"
      "_ = say(\"%d %d %d %d\\n\", i32(count(.[ 1, 2, 3 ])), i32(sum(.[ 10, 20 ])), i32(room.foes), i32(caught()))\n"
      "foes: while true { break foes }\n"
      "f := fn(foes: int) => foes + 1\n"
      "_ = say(\"%d %d\\n\", i32(f(4)), i32(foes.one()))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn one() -> int { return 1 }\n"
      "pub fn fail() -> error.{ bad }!int { return error.bad }\n",
      "3 133 5 1\n"
      "5 1\n" },
    { "private names of two packages that agree", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"a\"\n"
      "import \"b\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "const N := 1\n"
      "struct Thing { x: int }\n"
      "fn helper() -> int { return N }\n"
      "_ = say(\"%d %d %d\\n\", i32(helper()), i32(a.get()), i32(b.get()))\n"
      "_ = say(\"%d %d %d\\n\", i32(sizeof(Thing)), i32(a.size()), i32(b.size()))\n"
      "-- a/a.chibi\n"
      "package a\n"
      "import \"../b\"\n"
      "const N := 10\n"
      "struct Thing { x: int, y: int }\n"
      "fn helper() -> int { return N }\n"
      "pub fn get() -> int { return helper() + b.get() }\n"
      "pub fn size() -> int { return int(sizeof(Thing)) }\n"
      "-- b/b.chibi\n"
      "package b\n"
      "import \"../a\"\n"
      "const N := 100\n"
      "struct Thing { x: int, y: int, z: int }\n"
      "fn helper() -> int { return N }\n"
      "pub fn get() -> int { return helper() }\n"
      "pub fn size() -> int { return int(sizeof(Thing)) + a.size() }\n",
      "1 110 100\n"
      "8 16 40\n" },
    { "overloads, some of them public", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"shapes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "c := shapes.Circle.{ 2 }\n"
      "q := shapes.Square.{ 3 }\n"
      "_ = say(\"%d %d %d\\n\", i32(shapes.area(c)), i32(q.area()), i32(shapes.all(c, q)))\n"
      "-- shapes/a.chibi\n"
      "package shapes\n"
      "pub struct Circle { r: int }\n"
      "pub struct Square { w: int }\n"
      "struct Secret { n: int }\n"
      "pub fn area(c: Circle) -> int { return 3 * c.r * c.r }\n"
      "fn area(s: Secret) -> int { return s.n }\n"
      "pub fn area(s: Square) -> int { return s.w * s.w }\n"
      "pub fn all(c: Circle, s: Square) -> int { return area(c) + s.area() + Secret.{ 1000 }.area() }\n",
      "12 9 1021\n" },
    { "constants and conditions", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"settings\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "$if settings.DEBUG {\n"
      "    fn name() -> int { return 1 }\n"
      "} else {\n"
      "    fn name() -> int { return 2 }\n"
      "}\n"
      "const TABLE: [settings.SIZES.len]int = settings.SIZES\n"
      "fn pick($n: int) -> int { return n }\n"
      "_ = say(\"%d %d %d\\n\", i32(name()), i32(TABLE[1]), i32(pick(settings.MOST)))\n"
      "$for s in settings.SIZES {\n"
      "    _ = say(\"%d \", i32(s))\n"
      "}\n"
      "_ = say(\"%s\\n\", settings.TITLE.ptr)\n"
      "const SQUARE := $settings.square(settings.SIZES[0])\n"
      "_ = say(\"%d\\n\", i32(SQUARE))\n"
      "-- settings/a.chibi\n"
      "package settings\n"
      "pub const DEBUG := false\n"
      "pub const SIZES := int.[ 5, 6, 7 ]\n"
      "pub const MOST := 7\n"
      "pub const TITLE := \"chibi\"\n"
      "pub fn square(n: int) -> int { return n * n }\n",
      "2 6 7\n"
      "5 6 7 chibi\n"
      "25\n" },
    { "tagged unions and types in types", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"act\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn cost(a: act.Action) -> int {\n"
      "    switch a {\n"
      "        .wait => { return 1 }\n"
      "        .walk => { return a.walk.x }\n"
      "    }\n"
      "}\n"
      "x := act.Action.{ .walk = .{ 5, 6 } }\n"
      "_ = say(\"%d %d %d\\n\", i32(cost(x)), i32(cost(.wait)), i32(act.cost(x)))\n"
      "table: [2]act.Action = .[ .wait, .{ .walk = .{ 1, 2 } } ]\n"
      "_ = say(\"%d\\n\", i32(cost(table[1])))\n"
      "grid: @soa [..]act.Vec2\n"
      "grid.push(.{ 1, 2 })\n"
      "grid.push(.{ 3, 4 })\n"
      "_ = say(\"%d %d\\n\", i32(grid.x[1]), i32(grid[0].y))\n"
      "-- act/a.chibi\n"
      "package act\n"
      "pub enum Kind { wait, walk }\n"
      "pub struct Vec2 { x: int, y: int }\n"
      "pub union Action: Kind { wait, walk: Vec2 }\n"
      "pub fn cost(a: Action) -> int { return if a is .walk then a.walk.y else 0 }\n",
      "5 1 6\n"
      "1\n"
      "3 2\n" },
    { "defaults, named arguments and rest", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"draw\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d %d %d\\n\", i32(draw.line(1)), i32(draw.line(1, .width = 5)), i32(draw.sum(1, 2, 3)))\n"
      "_ = say(\"%d\\n\", i32(draw.boxed(.{ .w = 3 })))\n"
      "-- draw/a.chibi\n"
      "package draw\n"
      "const THIN := 2\n"
      "pub struct Box { w: int = 1, h: int = THIN }\n"
      "pub fn line(at: int, color: int = 100, width: int = THIN) -> int { return at + color + width }\n"
      "pub fn sum(xs: ..int) -> int { n := 0; for x in xs { n += x }; return n }\n"
      "pub fn boxed(b: Box) -> int { return b.w * b.h }\n",
      "103 106 6\n"
      "6\n" },
    { "operators of a package's type", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"vec\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "a := vec.Vec2.{ 1, 2 }\n"
      "b := a + vec.Vec2.{ 3, 4 } * 2\n"
      "_ = say(\"%g %g %g\\n\", b.x, b.y, f64(dot(a, b)))\n"
      "fn dot(a: vec.Vec2, b: vec.Vec2) -> f32 { return a.x * b.x + a.y * b.y }\n"
      "-- vec/a.chibi\n"
      "package vec\n"
      "pub struct Vec2 { x: f32, y: f32 }\n",
      "7 10 27\n" },
    { "C functions of a package", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"io\"\n"
      "io.print(\"one\")\n"
      "_ = io.puts(\"two\")\n"
      "-- io/a.chibi\n"
      "package io\n"
      "pub extern \"puts\" fn puts(text: cstring) -> i32\n"
      "extern fn putchar(c: i32) -> i32\n"
      "pub fn print(text: cstring) { _ = puts(text); _ = putchar(33); _ = putchar(10) }\n",
      "one\n"
      "!\n"
      "two\n" },
    { "questions about a package's types at run time", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "import \"std/meta\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Foe { name: string }\n"
      "fn show(t: type) {\n"
      "    name := meta.type_name(t)\n"
      "    _ = say(\"%.*s %d:\", i32(name.len), name.ptr, i32(sizeof(t)))\n"
      "    for f in meta.fields(t) {\n"
      "        part := meta.type_name(f.type)\n"
      "        _ = say(\" %.*s %.*s\", i32(f.name.len), f.name.ptr, i32(part.len), part.ptr)\n"
      "    }\n"
      "    _ = say(\"\\n\")\n"
      "}\n"
      "for t in type.[Foe, foes.Foe, foes.Kind, foes.Box(foes.Foe)] {\n"
      "    show(t)\n"
      "}\n"
      "show(foes.kept)\n"
      "found := meta.find(bitcast(u64, foes.kept))\n"
      "_ = say(\"%d %d %d\\n\", i32((found ?\? int) == foes.Foe), i32(foes.kept == Foe), i32(foes.is_own(foes.Foe)))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub enum Kind { small, big }\n"
      "pub struct Foe { hp: int, kind: Kind }\n"
      "pub struct Box($T: type) { item: T, next: ?*Box(T) }\n"
      "pub kept: type = Foe\n"
      "pub fn is_own(t: type) -> bool { return t == Foe }\n",
      "Foe 16: name string\n"
      "Foe 16: hp int kind Kind\n"
      "Kind 1: small void big void\n"
      "Box(Foe) 24: item Foe next ?*Box(Foe)\n"
      "Foe 16: hp int kind Kind\n"
      "1 0 1\n" },
    { "names for built-in packages", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "import \"foes\"\n"
      "const b := import \"std/bits\"\n"
      "const m := import \"std/meta\"\n"
      "const sys := import \"std/os\"\n"
      "const k := import \"std/c\"\n"
      "struct Foe { hp: int, name: string }\n"
      "fn names() -> string {\n"
      "    out := \"\"\n"
      "    $for f in m.fields(Foe) { out = f.name }\n"
      "    return out\n"
      "}\n"
      "fn first(f: m.Field) -> string => f.name\n"
      "const F := $first(m.fields(Foe)[0])\n"
      "fn hidden(b: int) -> int => b + 1\n"
      "fn local() -> int {\n"
      "    b := 5\n"
      "    return b\n"
      "}\n"
      "fn ones(x: u64) -> int => i64(b.count_ones(x))\n"
      "fn rest() -> int => k.strip(\"abcde\", \"ab\").len\n"
      "_ = say(\"%lld %s %s %lld\\n\", ones(7), names().ptr, F.ptr, sys.args.len)\n"
      "_ = say(\"%lld %lld %lld %lld %lld\\n\", hidden(1), local(), rest(), foes.ones(15), i64($(parse(\"b.count_ones(u64(31))\"))))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "const bits := import \"std/bits\"\n"
      "fn b() -> int => 100\n"
      "pub fn ones(x: u64) -> int => i64(bits.count_ones(x)) + b()\n",
      "3 name hp 1\n"
      "2 5 3 104 5\n" },
    { "a name for a built-in package in a program without other imports", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "const bits := import \"std/os\"\n"
      "const os := import \"std/bits\"\n"
      "_ = say(\"%lld %d\\n\", bits.args.len, i32(os.count_ones(u64(7))))\n",
      "1 3\n" },
    { "values of every type for a package's function", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"show\"\n"
      "import \"foes\"\n"
      "import \"own\"\n"
      "const m := import \"std/meta\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Boss { name: string, foe: foes.Foe, minions: [2]foes.Foe }\n"
      "fn takes(v: any) -> int => m.number(v) + 1\n"
      "\n"
      "boss := Boss.{ \"Bog\", .{ 7, .slime }, .[ .{ 1, .rat }, .{ 2, .slime } ] }\n"
      "show.value(boss)\n"
      "show.value(&boss.foe)\n"
      "show.values(1, true, foes.Kind.rat, \"text\", foes.Foe, .{ .x = 5 }, foes.Action.{ .walk = 9 })\n"
      "foe := boss.foe\n"
      "m.pointer(foes.Foe, show.last(&foe)!!).*.hp = 12\n"
      "_ = say(\"%d %d %d\\n\", i32(foe.hp), i32(takes(foe.kind)), i32(foes.asks(boss.minions[1])))\n"
      "_ = say(\"%d %d\\n\", i32(own.any.{ 3 }.x), i32(own.first(own.any.{ 4 })))\n"
      "own.both(own.any.{ 5 }, 6)\n"
      "-- show/a.chibi\n"
      "package show\n"
      "import \"std/meta\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "\n"
      "fn text(s: string) { _ = say(\"%.*s\", i32(s.len), s.ptr) }\n"
      "\n"
      "pub fn value(v: any) {\n"
      "    part(v)\n"
      "    text(\"\\n\")\n"
      "}\n"
      "\n"
      "fn part(v: any) {\n"
      "    switch meta.kind(v.type) {\n"
      "        .struct => {\n"
      "            text(meta.type_name(v.type))\n"
      "            text(\"{\")\n"
      "            for f in meta.fields(v.type) {\n"
      "                text(\" \")\n"
      "                text(f.name)\n"
      "                text(\"=\")\n"
      "                part(meta.field(v, f))\n"
      "            }\n"
      "            text(\" }\")\n"
      "        }\n"
      "        .union => {\n"
      "            text(\".\")\n"
      "            text(meta.member(v)!!.name)\n"
      "        }\n"
      "        .array => {\n"
      "            for k in 0..meta.count(v) {\n"
      "                part(meta.item(v, k))\n"
      "            }\n"
      "        }\n"
      "        .pointer => {\n"
      "            text(\"&\")\n"
      "            part(meta.target(v)!!)\n"
      "        }\n"
      "        .enum => text(meta.member(v)!!.name)\n"
      "        .int, .bool => _ = say(\"%d\", i32(meta.number(v)))\n"
      "        .slice => text(meta.pointer(string, v).*)\n"
      "        .type => text(meta.type_name(meta.pointer(type, v).*))\n"
      "        _ => text(\"?\")\n"
      "    }\n"
      "}\n"
      "\n"
      "pub fn values(vs: ..any) {\n"
      "    for v in vs { value(v) }\n"
      "}\n"
      "\n"
      "pub fn last(vs: ..any) -> ?any => meta.target(vs[vs.len - 1])\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "import \"std/meta\"\n"
      "pub enum Kind { slime, rat }\n"
      "pub enum Doing { wait, walk }\n"
      "pub union Action: Doing { wait, walk: int }\n"
      "pub struct Foe { hp: int, kind: Kind }\n"
      "pub fn asks(v: any) -> int => if v.type == Foe then meta.pointer(Foe, v).*.hp else -1\n"
      "-- own/a.chibi\n"
      "package own\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "pub struct any { x: int }\n"
      "pub fn first(v: any) -> int => v.x\n"
      "pub fn both(a: any, b: int) { _ = say(\"%d\\n\", i32(a.x + b)) }\n",
      "Boss{ name=Bog foe=Foe{ hp=7 kind=slime } minions=Foe{ hp=1 kind=rat }Foe{ hp=2 kind=slime } }\n"
      "&Foe{ hp=7 kind=slime }\n"
      "1\n"
      "1\n"
      "rat\n"
      "text\n"
      "Foe\n"
      "struct { x: int }{ x=5 }\n"
      ".walk\n"
      "12 1 2\n"
      "3 4\n"
      "11\n" },
    { "the program's own any and a package's", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"show\"\n"
      "struct any { hp: int }\n"
      "fn hurt(v: any) -> int => v.hp - 1\n"
      "fn takes(v: any, w: int) -> int => v.hp + w\n"
      "x := any.{ 3 }\n"
      "show.number(hurt(x))\n"
      "show.number(x.hp)\n"
      "show.number(takes(.{ .hp = 4 }, 5))\n"
      "show.number(show.fields(.{ .a = 1, .b = 2 }))\n"
      "-- show/a.chibi\n"
      "package show\n"
      "import \"std/meta\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "pub fn number(v: any) { _ = say(\"%d\\n\", i32(meta.number(v))) }\n"
      "pub fn fields(v: any) -> int => meta.fields(v.type).len\n",
      "2\n"
      "3\n"
      "9\n"
      "2\n" },
};

TEST_CASE(names_what_packages_share)
{
    REQUIRE(all_run(NAMES, sizeof NAMES / sizeof NAMES[0]));
    return true;
}

static const Project DOT_CALLS[] = {
    { "the package that declares the type", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "foe := foes.make(10)\n"
      "foe.hurt(3)\n"
      "_ = say(\"%d %d\\n\", i32(foe.hp), i32(foe.left()))\n"
      "p := &foe\n"
      "p.hurt(1)\n"
      "_ = say(\"%d %d\\n\", i32(foe.hp), i32(p.left()))\n"
      "all := foes.Foe.[foe, foe]\n"
      "_ = say(\"%d\\n\", i32(all[0..].total()))\n"
      "_ = say(\"%d\\n\", i32(all.total()))\n"
      "k := foes.Kind.fast\n"
      "_ = say(\"%d\\n\", i32(k.speed()))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub enum Kind { slow, fast }\n"
      "pub struct Foe { hp: int }\n"
      "pub fn make(hp: int) -> Foe { return Foe.{ .hp = hp } }\n"
      "pub fn hurt(foe: *Foe, n: int) { foe.hp -= n }\n"
      "pub fn left(foe: Foe) -> int { return foe.hp.doubled() }\n"
      "pub fn total(all: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for foe in all { sum += foe.hp }\n"
      "    return sum\n"
      "}\n"
      "pub fn speed(kind: Kind) -> int { return if kind == .fast then 9 else 1 }\n"
      "fn doubled(n: int) -> int { return n * 2 }\n",
      "7 14\n"
      "6 12\n"
      "12\n"
      "12\n"
      "9\n" },
    { "the caller's own function first if it takes the value", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Door { hp: int }\n"
      "fn hurt(door: *Door, n: int) { door.hp -= 10 * n }\n"
      "fn heal(foe: *foes.Foe, n: int) { foe.hp += 100 * n }\n"
      "foe := foes.Foe.{ .hp = 10 }\n"
      "door := Door.{ .hp = 100 }\n"
      "foe.hurt(3)\n"
      "door.hurt(3)\n"
      "_ = say(\"%d %d\\n\", i32(foe.hp), i32(door.hp))\n"
      "foe.heal(1)\n"
      "foes.heal(&foe, 1)\n"
      "_ = say(\"%d\\n\", i32(foe.hp))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "pub fn hurt(foe: *Foe, n: int) { foe.hp -= n }\n"
      "pub fn heal(foe: *Foe, n: int) { foe.hp += n }\n",
      "7 70\n"
      "108\n" },
    { "a private function", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foe := foes.Foe.{ .hp = 10 }\n"
      "foe.secret()\n"
      "foe.unknown()\n"
      "foe.shown\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "fn secret(foe: *Foe) { }\n"
      "pub fn shown(foe: *Foe) { }\n",
      "main.chibi:3:5: `secret` is private to the package `foes`; write `pub` before it at foes/a.chibi:3:4 to use it here\n"
      "main.chibi:4:5: `foes.Foe` has no member `unknown`\n"
      "main.chibi:5:5: `foes.Foe` has no member `shown`; the function `shown` needs a call, as in `.shown()`\n" },
    { "overloads, some of them private", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "foe := foes.Foe.{ .hp = 10 }\n"
      "boss := foes.Boss.{ .hp = 10 }\n"
      "_ = say(\"%d %d\\n\", i32(foes.power(foe)), i32(foe.power()))\n"
      "_ = say(\"%d %d\\n\", i32(foes.power(boss)), i32(boss.power()))\n"
      "_ = say(\"%d\\n\", i32(foes.all(foe, boss)))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "pub struct Boss { hp: int }\n"
      "fn power(n: int) -> int { return n }\n"
      "pub fn power(foe: Foe) -> int { return foe.hp.power() }\n"
      "fn power(a: Foe, b: Boss) -> int { return power(a) + power(b) }\n"
      "pub fn power(boss: Boss) -> int { return 100 * boss.hp.power() }\n"
      "pub fn all(foe: Foe, boss: Boss) -> int { return power(foe, boss) + power(1) }\n",
      "10 10\n"
      "1000 1000\n"
      "1011\n" },
    { "a private overload", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "_ = foes.power(3)\n"
      "n := 3\n"
      "_ = n.power()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "fn power(n: int) -> int { return n }\n"
      "pub fn power(foe: Foe) -> int { return foe.hp.power() }\n",
      "main.chibi:2:10: no `power` takes these arguments\n"
      "main.chibi:2:10: a candidate: the `power` at foes/a.chibi:4:8\n"
      "main.chibi:4:7: `int` has no member `power`\n" },
    { "a generic function of one package with a type of another", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"sets\"\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Item { n: int }\n"
      "fn value(item: Item) -> int { return item.n }\n"
      "items := Item.[.{ 1 }, .{ 2 }]\n"
      "_ = say(\"%d\\n\", i32(sets.total(items[0..])))\n"
      "all := foes.Foe.[.{ 5 }, .{ 6 }]\n"
      "_ = say(\"%d\\n\", i32(sets.total(all[0..])))\n"
      "-- sets/a.chibi\n"
      "package sets\n"
      "pub fn total(items: []$T) -> int {\n"
      "    sum := 0\n"
      "    for item in items { sum += item.value() }\n"
      "    return sum\n"
      "}\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "pub fn value(foe: Foe) -> int { return foe.hp * 10 }\n",
      "3\n"
      "110\n" },
    { "lists and checked pointers of a type from another package", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "list: [..]foes.Foe\n"
      "list.push(.{ .hp = 3 })\n"
      "list.push(foes.Foe.{ .hp = 4 })\n"
      "list.hurt_all(1)\n"
      "_ = say(\"%d %d %d\\n\", i32(list.len), i32(list[0].hp), i32(list[1].hp))\n"
      "maybe: ?*foes.Foe = &list[0]\n"
      "if maybe { maybe.hurt(1) }\n"
      "_ = say(\"%d\\n\", i32(list[0].hp))\n"
      "spare: ?foes.Foe = nil\n"
      "_ = say(\"%d\\n\", i32(spare.or_zero()))\n"
      "list.free()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "pub fn hurt(foe: *Foe, n: int) { foe.hp -= n }\n"
      "pub fn hurt_all(all: []Foe, n: int) { for &foe in all { foe.hurt(n) } }\n"
      "pub fn or_zero(foe: ?Foe) -> int { return if foe then foe.hp else 0 }\n",
      "2 2 3\n"
      "1\n"
      "0\n" },
    { "names of arguments across packages", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "foe := foes.make(.hp = 10, .name = \"imp\")\n"
      "foe.hurt(.by = 3)\n"
      "foes.hurt(&foe, .by = 1, .twice = true)\n"
      "_ = say(\"%d %s\\n\", i32(foe.hp), foe.name.ptr)\n"
      "foe.hurt(.much = 3)\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int, name: string }\n"
      "pub fn make(name: string, hp: int) -> Foe { return Foe.{ hp, name } }\n"
      "pub fn hurt(foe: *Foe, by: int, twice: bool = false) { foe.hp -= if twice then 2 * by else by }\n",
      "main.chibi:7:11: `hurt` has no parameter `much`, only `foe`, `by` and `twice`\n" },
    { "the program's functions seen from a package", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"a\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Foe { hp: int }\n"
      "fn score(foe: Foe) -> int { return foe.hp + 1 }\n"
      "_ = say(\"%d\\n\", i32(a.best(Foe.{ 7 })))\n"
      "-- a/a.chibi\n"
      "package a\n"
      "pub fn best(x: $T) -> int { return x.score() }\n",
      "8\n" },
    { "a third package's function needs its package", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "import \"combat\"\n"
      "foe := foes.Foe.{ 7 }\n"
      "combat.hit(&foe)\n"
      "foe.hit()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "-- combat/a.chibi\n"
      "package combat\n"
      "import \"../foes\"\n"
      "pub fn hit(foe: *foes.Foe) { foe.hp -= 1 }\n",
      "main.chibi:5:5: `foes.Foe` has no member `hit`, but the package `combat` has a function that takes it; write `combat.hit(...)`\n" },
    { "own max and sort beside the built-in ones", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"vecs\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "a := vecs.V.{ 1, 5 }\n"
      "b := vecs.V.{ 3, 2 }\n"
      "c := a.max(b)\n"
      "_ = say(\"%d %d %d\\n\", i32(c.p), i32(c.q), i32(max(3, 4)))\n"
      "d := vecs.max(a, b)\n"
      "_ = say(\"%d %d %d\\n\", i32(d.p), i32(d.q), i32(vecs.widest(3, 9)))\n"
      "_ = vecs.max(1, 2)\n"
      "xs := int.[3, 1, 2]\n"
      "xs.sort()\n"
      "sort(xs[0..])\n"
      "_ = say(\"%d %d %d\\n\", i32(xs[0]), i32(xs[1]), i32(xs[2]))\n"
      "-- vecs/a.chibi\n"
      "package vecs\n"
      "pub struct V { p: int, q: int }\n"
      "pub fn max(a: V, b: V) -> V { return V.{ max(a.p, b.p), max(a.q, b.q) } }\n"
      "pub fn widest(a: int, b: int) -> int { return max(a, b) }\n",
      "main.chibi:9:14: `untyped integer` and `vecs.V` don't mix without a conversion\n"
      "main.chibi:9:17: `untyped integer` and `vecs.V` don't mix without a conversion\n" },
};

TEST_CASE(finds_methods_of_packages)
{
    REQUIRE(all_run(DOT_CALLS, sizeof DOT_CALLS / sizeof DOT_CALLS[0]));
    return true;
}

static const Project MACROS[] = {
    { "a macro declares in the package that uses it", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Foe { hp: int, speed: int }\n"
      "$lib.getters(Foe)\n"
      "foe := Foe.{ 10, 3 }\n"
      "_ = say(\"%d %d\\n\", i32(get_hp(foe)), i32(foe.get_speed()))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "import \"std/meta\"\n"
      "fn scaled(n: int) -> int { return n * 2 }\n"
      "pub fn getters($T: type) -> code {\n"
      "    return $code {\n"
      "        $for f in meta.fields(T) {\n"
      "            fn $(\"get_\", f.name)(v: $(T)) -> int { return scaled(v.$(f.name)) }\n"
      "        }\n"
      "    }\n"
      "}\n",
      "20 6\n" },
    { "names that the macro's package doesn't know", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn on_start(n: int) -> int { return n + 1 }\n"
      "const LIMIT := 40\n"
      "struct Foe { hp: int }\n"
      "fn go() -> int {\n"
      "    $lib.start(3)\n"
      "    return 0\n"
      "}\n"
      "_ = go()\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "extern \"printf\" fn say_it(format: cstring, ..) -> i32\n"
      "fn own(n: int) -> int { return n * 100 }\n"
      "pub fn start(n: int) -> code => $code {\n"
      "    foe := Foe.{ .hp = on_start($n) }\n"
      "    _ = say_it(\"%d %d %d\\n\", i32(foe.hp), i32(LIMIT), i32(own($n)))\n"
      "}\n",
      "4 40 300\n" },
    { "a name that both packages declare", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn helper() -> int { return 1 }\n"
      "fn made() -> int { return 10 }\n"
      "_ = say(\"%d %d %d\\n\", i32($lib.plain()), i32($lib.from_text()), i32($lib.from_name(\"made\")))\n"
      "_ = say(\"%d\\n\", i32($lib.from_name(\"only\")))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "import \"std/meta\"\n"
      "fn helper() -> int { return 2 }\n"
      "fn made() -> int { return 20 }\n"
      "fn only() -> int { return 30 }\n"
      "pub fn plain() -> code => $code(helper())\n"
      "pub fn from_text() -> code => parse(\"helper()\")\n"
      "pub fn from_name(name: string) -> code => $code($(meta.ident(name))())\n",
      "2 2 10\n"
      "30\n" },
    { "locals of a macro and of the function around it", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn go(n: int) -> int {\n"
      "    tmp := n\n"
      "    total := 0\n"
      "    $lib.twice($code {\n"
      "        total += tmp\n"
      "        total += count\n"
      "    })\n"
      "    return total + tmp\n"
      "}\n"
      "_ = say(\"%d\\n\", i32(go(5)))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "pub fn twice(body: code) -> code => $code {\n"
      "    $(\"count\") := 100\n"
      "    for tmp in 0..2 {\n"
      "        $body\n"
      "        _ = tmp\n"
      "    }\n"
      "}\n",
      "215\n" },
    { "a local of the caller by its name", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "fn go(n: int) -> int {\n"
      "    total := n\n"
      "    $lib.add()\n"
      "    return total\n"
      "}\n"
      "_ = go(5)\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "pub fn add() -> code => $code {\n"
      "    total += 1\n"
      "}\n",
      "lib/a.chibi:3:5: a macro of another package can't see the local `total` where it is used; take it as a parameter, as in `total: code`, and write `$total`\n" },
    { "a macro in a macro of another package", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"one\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn deep() -> int { return 7 }\n"
      "fn shared() -> int { return 1000 }\n"
      "_ = say(\"%d\\n\", i32($one.outer(5)))\n"
      "-- one/a.chibi\n"
      "package one\n"
      "import \"../two\"\n"
      "fn shared() -> int { return 10 }\n"
      "fn mine() -> int { return 1 }\n"
      "pub fn outer(n: code) -> code => $code(mine() + $two.inner($code($n + shared())))\n"
      "-- two/a.chibi\n"
      "package two\n"
      "fn shared() -> int { return 100 }\n"
      "pub fn inner(n: code) -> code => $code($n + shared() + deep())\n",
      "123\n" },
    { "dot calls in a macro's code", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "import \"game\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Foe { hp: int }\n"
      "fn twice(n: int) -> int { return 2 * n }\n"
      "fn update(foe: *Foe) { foe.hp += 1 }\n"
      "foe := Foe.{ 5 }\n"
      "$lib.step(foe)\n"
      "_ = say(\"%d %d\\n\", i32(foe.hp), i32($lib.sum(foe.hp)))\n"
      "_ = say(\"%d\\n\", i32(game.run()))\n"
      "-- game/a.chibi\n"
      "package game\n"
      "import \"../lib\"\n"
      "struct Bird { hp: int }\n"
      "fn update(bird: *Bird) { bird.hp += 10 }\n"
      "fn twice(n: int) -> int { return 20 * n }\n"
      "pub fn run() -> int {\n"
      "    bird := Bird.{ 5 }\n"
      "    $lib.step(bird)\n"
      "    return $lib.sum(bird.hp)\n"
      "}\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "fn thrice(n: int) -> int { return 3 * n }\n"
      "pub fn step(v: code) -> code => $code { $(v).update() }\n"
      "pub fn sum(n: code) -> code => $code($(n).thrice() + $(n).twice())\n",
      "6 30\n"
      "345\n" },
    { "names made at the top level of a package", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d %d %d\\n\", i32(lib.get_a()), i32(lib.get_b()), i32(lib.sum()))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "$for name, i in string.[\"a\", \"b\"] {\n"
      "    pub fn $(\"get_\", name)() -> int { return $(i) + 1 }\n"
      "}\n"
      "$for name in string.[\"c\"] {\n"
      "    fn $(\"get_\", name)() -> int { return 3 }\n"
      "}\n"
      "pub fn sum() -> int { return get_a() + get_b() + get_c() }\n",
      "1 2 6\n" },
    { "text that a macro parses at the top level", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn base() -> int { return 5 }\n"
      "$lib.declare()\n"
      "_ = say(\"%d %d\\n\", i32(one()), i32(one_more()))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "import \"std/meta\"\n"
      "fn hidden() -> int { return 40 }\n"
      "pub fn declare() -> code => parse(TEXT)\n"
      "const TEXT := \"fn one() -> int { return base() + hidden() }\\nfn one_more() -> int { return one() + 1 }\\n$for i in 0..1 { fn deeper() -> int { return base() } }\\n\"\n",
      "45 46\n" },
    { "a struct that a macro makes", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "$lib.thing(\"Foe\")\n"
      "fn hurt(foe: *Foe, n: int) { foe.hp -= n }\n"
      "foe := Foe.{ .hp = 9 }\n"
      "foe.hurt(2)\n"
      "_ = say(\"%d\\n\", i32(foe.hp))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "pub fn thing(name: string) -> code => $code {\n"
      "    struct $(name) { hp: int }\n"
      "}\n",
      "7\n" },
    { "generic structs and type functions of a package", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "s: lib.Stack(int) = .{}\n"
      "s.put(3)\n"
      "s.put(4)\n"
      "_ = say(\"%d %d\\n\", i32(s.top()), i32(s.count))\n"
      "p := lib.Pair(int, f64).{ 2, 1.5 }\n"
      "_ = say(\"%.2f\\n\", p.product())\n"
      "v: lib.Ring(i32, 4) = .{}\n"
      "v.add(8)\n"
      "_ = say(\"%d\\n\", v.items[0])\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "pub struct Stack($T: type) { items: [8]T, count: int }\n"
      "pub fn put(s: *Stack($T), v: T) {\n"
      "    s.items[s.count] = v\n"
      "    s.count += 1\n"
      "}\n"
      "pub fn top(s: Stack($T)) -> T { return s.items[s.count - 1] }\n"
      "pub struct Pair($A: type, $B: type) { a: A, b: B }\n"
      "pub fn product(p: Pair($A, $B)) -> f64 { return f64(p.a) * f64(p.b) }\n"
      "pub fn Ring($T: type, $n: int) -> type {\n"
      "    return struct { items: [n]T, first: int }\n"
      "}\n"
      "pub fn add(r: *$R, v: i32) { r.items[r.first] = v }\n",
      "4 2\n"
      "3.00\n"
      "8\n" },
    { "a generator's own max in a package", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d %d\\n\", i32(max(3, 4)), i32(lib.most()))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "struct V { x: int }\n"
      "$for T in type.[V] {\n"
      "    fn max(a: $(T), b: $(T)) -> $(T) { return if a.x > b.x then a else b }\n"
      "}\n"
      "pub fn most() -> int { return max(V.{ 5 }, V.{ 6 }).x + max(1, 2) }\n",
      "4 8\n" },
    { "a declaration under a condition", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d\\n\", i32(lib.here()))\n"
      "_ = say(\"%d\\n\", i32(lib.away()))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "$if target_os == .windows {\n"
      "    pub fn here() -> int { return 1 }\n"
      "    pub fn away() -> int { return 1 }\n"
      "} else {\n"
      "    pub fn here() -> int { return 2 }\n"
      "}\n",
      "main.chibi:4:25: `away` is declared only at lib/a.chibi:4:12, in a branch that isn't compiled\n" },
    { "overloads that a macro declares", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct A { x: int }\n"
      "struct B { y: int }\n"
      "$lib.shows(A, \"x\")\n"
      "$lib.shows(B, \"y\")\n"
      "_ = say(\"%d %d %d\\n\", i32(show(A.{ 1 })), i32(B.{ 2 }.show()), i32(show(5)))\n"
      "fn show(n: int) -> int { return n * 1000 }\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "fn show(n: int) -> int { return n * 10 }\n"
      "pub fn shows($T: type, name: string) -> code => $code {\n"
      "    fn show(v: $(T)) -> int { return show(v.$(name)) }\n"
      "}\n",
      "10 20 5000\n" },
    { "private names of a macro's package stay out of reach", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d\\n\", i32($lib.fine()))\n"
      "_ = lib.secret()\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "fn secret() -> int { return 3 }\n"
      "pub fn fine() -> code => $code(secret())\n",
      "main.chibi:4:9: `secret` is private to the package `lib`; write `pub` before it at lib/a.chibi:2:4 to use it here\n" },
    { "code with several items in a file that imports", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"made\"\n"
      "import \"tones\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn first(tone: tones.Tone) -> int { return int(tone) }\n"
      "$made.table(.high)\n"
      "$for by in int.[1, 2] {\n"
      "    {\n"
      "        p := $by\n"
      "        q := first(tones.Tone.low) + $by\n"
      "        _ = say(\"%d %d\\n\", i32(p), i32(q))\n"
      "    }\n"
      "}\n"
      "_ = say(\"%d %d %d\\n\", i32(LOW), i32(HIGH), i32(first(.high)))\n"
      "$made.three($code { _ = say(\"one\\n\") }, $code { _ = say(\"two\\n\") })\n"
      "-- made/a.chibi\n"
      "package made\n"
      "import \"../tones\"\n"
      "pub fn table(tone: tones.Tone) -> code {\n"
      "    picked: [2]tones.Tone\n"
      "    picked[1] = tone\n"
      "    return $code {\n"
      "        const $(\"LOW\") := $int(picked[0])\n"
      "        const $(\"HIGH\") := $int(picked[1])\n"
      "    }\n"
      "}\n"
      "pub fn three(a: code, b: code) -> code {\n"
      "    kept: tones.Tone = .low\n"
      "    inner := $code { $b; $b }\n"
      "    return $code {\n"
      "        $a\n"
      "        $inner\n"
      "        $if int(kept) == 0 {\n"
      "            $a\n"
      "            $a\n"
      "        }\n"
      "    }\n"
      "}\n"
      "-- tones/a.chibi\n"
      "package tones\n"
      "pub enum Tone { low, high = 5 }\n",
      "1 1\n"
      "2 2\n"
      "0 5 5\n"
      "one\n"
      "two\n"
      "two\n"
      "one\n"
      "one\n" },
    { "a name for the caller's code", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"tools\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn sum(xs: []int) -> int {\n"
      "    total := 0\n"
      "    x := 1000\n"
      "    $tools.each(\"item\", $code(xs), $code { total += item })\n"
      "    $tools.with(\"item\", $code(xs[0] * 100), $code { total += item })\n"
      "    return total + x\n"
      "}\n"
      "_ = say(\"%d\\n\", i32(sum(.[ 1, 2, 3 ])))\n"
      "-- tools/a.chibi\n"
      "package tools\n"
      "pub fn each(name: string, xs: code, body: code) -> code => $code {\n"
      "    for x in $xs {\n"
      "        $name := x\n"
      "        $body\n"
      "    }\n"
      "}\n"
      "pub fn with(name: string, value: code, body: code) -> code => $code {\n"
      "    {\n"
      "        $name := $value\n"
      "        $body\n"
      "    }\n"
      "}\n",
      "1106\n" },
    { "code that names a macro's local", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"tools\"\n"
      "fn f(xs: []int) -> int {\n"
      "    total := 0\n"
      "    $tools.each($code(xs), $code { total += x })\n"
      "    return total\n"
      "}\n"
      "-- tools/a.chibi\n"
      "package tools\n"
      "pub fn each(xs: code, body: code) -> code => $code {\n"
      "    for x in $xs {\n"
      "        $body\n"
      "    }\n"
      "}\n",
      "main.chibi:4:45: `x` is a local inside a macro of another package, so code handed to the macro can't see it; a macro can take the name as a string and declare it with `$name := …`\n" },
};

TEST_CASE(places_code_of_packages)
{
    REQUIRE(all_run(MACROS, sizeof MACROS / sizeof MACROS[0]));
    return true;
}

static const Project CONTEXTS[] = {
    { "each package has its own fields", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "import \"sound\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context {\n"
      "    style: int = 1\n"
      "    ui.style = 20\n"
      "}\n"
      "fn show() { _ = say(\"%d %d %d\\n\", i32(context.style), i32(context.ui.style), i32(context.sound.volume)) }\n"
      "show()\n"
      "{\n"
      "    context.style = 5\n"
      "    context.ui.style = 50\n"
      "    show()\n"
      "    ui.show()\n"
      "    sound.show()\n"
      "}\n"
      "show()\n"
      "ui.show()\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { style: int = 10, scale: f32 = 1.5 }\n"
      "pub fn show() { _ = say(\"ui %d %g\\n\", i32(context.style), f64(context.scale)) }\n"
      "-- sound/a.chibi\n"
      "package sound\n"
      "import \"../ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { volume: int = 7 }\n"
      "pub fn show() {\n"
      "    _ = say(\"sound %d %d\\n\", i32(context.volume), i32(context.ui.style))\n"
      "    context.ui.style = 99\n"
      "    context.volume = 1\n"
      "    ui.show()\n"
      "    _ = say(\"sound %d %d\\n\", i32(context.volume), i32(context.ui.style))\n"
      "}\n",
      "1 20 7\n"
      "5 50 7\n"
      "ui 50 1.5\n"
      "sound 7 50\n"
      "ui 99 1.5\n"
      "sound 1 99\n"
      "1 20 7\n"
      "ui 20 1.5\n" },
    { "a whole part and copies", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { style: int = 1 }\n"
      "saved := context\n"
      "_ = say(\"%d %d\\n\", i32(saved.style), i32(saved.ui.style))\n"
      "saved.ui.style = 3\n"
      "{\n"
      "    context = saved\n"
      "    ui.show()\n"
      "    context.ui = .{ .style = 4 }\n"
      "    ui.show()\n"
      "    part := context.ui\n"
      "    part.scale = 8\n"
      "    context.ui = part\n"
      "    ui.show()\n"
      "}\n"
      "{\n"
      "    context = .{ .style = 2, .ui = .{ .style = 5, .scale = 0.5 } }\n"
      "    ui.show()\n"
      "    _ = say(\"%d\\n\", i32(context.style))\n"
      "}\n"
      "{\n"
      "    context = .{ .style = 2 }\n"
      "    ui.show()\n"
      "}\n"
      "ui.show()\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { style: int = 10, scale: f32 = 1.5 }\n"
      "pub fn show() { _ = say(\"ui %d %g\\n\", i32(context.style), f64(context.scale)) }\n",
      "1 10\n"
      "ui 3 1.5\n"
      "ui 4 1.5\n"
      "ui 4 8\n"
      "ui 5 0.5\n"
      "2\n"
      "ui 10 1.5\n"
      "ui 10 1.5\n" },
    { "several blocks and nested unnamed structs", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d %d %d %d\\n\", i32(context.ui.a), i32(context.ui.b), i32(context.ui.x), i32(context.ui.c))\n"
      "context.ui.x = 9\n"
      "_ = say(\"%d\\n\", i32(ui.sum()))\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "context { a: int = 1, struct { x: int, y: int } }\n"
      "context { b: int = 2 }\n"
      "pub fn sum() -> int { return context.a + context.b + context.c + context.x + context.y }\n"
      "-- ui/b.chibi\n"
      "package ui\n"
      "context { c: int = 3, y = 40 }\n",
      "1 2 0 3\n"
      "55\n" },
    { "temp in packages", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "import \"own\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { temp: int = 5 }\n"
      "_ = say(\"%d\\n\", i32(context.temp))\n"
      "_ = say(\"%d %d\\n\", i32(lib.scratch()), i32(own.scratch()))\n"
      "{\n"
      "    context.temp = 6\n"
      "    _ = say(\"%d %d %d\\n\", i32(context.temp), i32(lib.scratch()), i32(own.scratch()))\n"
      "}\n"
      "{\n"
      "    context = .{ .temp = 8 }\n"
      "    _ = say(\"%d %d %d\\n\", i32(context.temp), i32(lib.scratch()), i32(own.scratch()))\n"
      "}\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "pub fn scratch() -> int {\n"
      "    mark := context.temp.mark()\n"
      "    xs := context.temp.alloc(int, 4)\n"
      "    xs[0..] = 3\n"
      "    n := xs[0] + xs[3] + xs.len\n"
      "    context.temp.restore(mark)\n"
      "    return n\n"
      "}\n"
      "-- own/a.chibi\n"
      "package own\n"
      "context { temp: f64 = 2.5 }\n"
      "pub fn scratch() -> int { return int(context.temp * 10) }\n",
      "5\n"
      "10 25\n"
      "6 10 25\n"
      "8 10 25\n" },
    { "the built-in temp beside a package's own", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"own\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "xs := context.temp.alloc(int, 4)\n"
      "_ = say(\"%d %d %g\\n\", i32(xs.len), i32(own.scratch()), context.own.temp)\n"
      "-- own/a.chibi\n"
      "package own\n"
      "context { temp: f64 = 2.5 }\n"
      "pub fn scratch() -> int { return int(context.temp * 10) }\n",
      "4 25 2.5\n" },
    { "the allocator is everybody's", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "extern \"malloc\" fn c_alloc(n: u64) -> ?[*]u8\n"
      "struct Own { allocator: Allocator, n: int }\n"
      "fn run_own(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {\n"
      "    own := bitcast(*Own, a)\n"
      "    own.n += 1\n"
      "    return if want == 0 then nil else c_alloc(want)\n"
      "}\n"
      "own := Own.{ .{ run_own }, 0 }\n"
      "context { allocator = &own.allocator }\n"
      "_ = say(\"%d\\n\", i32(lib.count()))\n"
      "_ = say(\"%d\\n\", i32(own.n))\n"
      "-- lib/a.chibi\n"
      "package lib\n"
      "struct Heap { allocator: Allocator, n: int }\n"
      "pub fn count() -> int {\n"
      "    xs: [..]int\n"
      "    xs.push(1)\n"
      "    ys := xs.allocator == context.allocator\n"
      "    return xs.len + int(ys)\n"
      "}\n",
      "2\n"
      "1\n" },
    { "starting values: mistakes", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "import \"plain\"\n"
      "context {\n"
      "    ui.styl = 1\n"
      "    ui.style = 1\n"
      "    ui.style = 2\n"
      "    uo.style = 3\n"
      "    plain.x = 4\n"
      "    style = 5\n"
      "    allocator: int\n"
      "}\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "context { style: int, theme: *int, allocator: int = 3 }\n"
      "context { style: int }\n"
      "context { temp = 4 }\n"
      "-- plain/a.chibi\n"
      "package plain\n"
      "import \"../ui\"\n"
      "context {\n"
      "    ui.style = 4\n"
      "    allocator = nil\n"
      "    y = 2\n"
      "}\n",
      "main.chibi:4:8: the package `ui` adds no field `styl` to the context\n"
      "main.chibi:6:8: the context's field `style` already gets a starting value at main.chibi:5:8\n"
      "main.chibi:7:5: unknown name `uo`\n"
      "main.chibi:8:11: the package `plain` adds no field `x` to the context\n"
      "main.chibi:9:5: no `context` block has a field `style`; to add one, give it a type, as in `style: T = ...`\n"
      "main.chibi:10:5: the context already has a field `allocator`, which says where new lists take their memory; give this one another name\n"
      "ui/a.chibi:2:23: `*int` has no zero value, so the context's field `theme` needs a starting value: here, as in `theme: *int = ...`, or in the program, as in `context { ui.theme = ... }`\n"
      "ui/a.chibi:2:36: the context already has a field `allocator`, which says where new lists take their memory; give this one another name\n"
      "ui/a.chibi:3:11: the context already has a field `style`, declared at ui/a.chibi:2:11\n"
      "ui/a.chibi:4:11: a package gives starting values only to its own context fields; the program sets the one of `temp`\n"
      "plain/a.chibi:4:8: a package gives starting values only to its own context fields; the program sets the one of `style`\n"
      "plain/a.chibi:5:5: a package gives starting values only to its own context fields; the program sets the one of `allocator`\n"
      "plain/a.chibi:6:5: no `context` block has a field `y`; to add one, give it a type, as in `y: T = ...`\n" },
    { "reads that miss", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { mine: int = 3 }\n"
      "fn go() {\n"
      "    _ = say(\"%d\\n\", i32(context.style))\n"
      "    _ = say(\"%d\\n\", i32(context.ui.styl))\n"
      "    _ = say(\"%d\\n\", i32(context.other))\n"
      "    context.ui.mine = 4\n"
      "    x: string = context.ui\n"
      "}\n"
      "go()\n"
      "ui.go()\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "context { style: int = 1 }\n"
      "pub fn go() {\n"
      "    context.mine = 2\n"
      "    context.ui.style = 3\n"
      "    context = .{ .style = 4 }\n"
      "    c := Context.{}\n"
      "}\n",
      "main.chibi:5:33: the context's field `style` belongs to the package `ui`; write `context.ui.style`\n"
      "main.chibi:6:36: `ui.Context` has no member `styl`\n"
      "main.chibi:7:33: `Context` has no member `other`\n"
      "main.chibi:8:16: `ui.Context` has no member `mine`\n"
      "main.chibi:9:25: `ui.Context` and `string` don't mix without a conversion\n"
      "ui/a.chibi:4:13: `mine` is a context field of the program, which a package can't see; declare it in this package, or take it as a parameter\n"
      "ui/a.chibi:5:13: `Context` has no member `ui`\n"
      "ui/a.chibi:6:16: a package can't build a whole `Context`, since that would reset the fields of others; change single fields, or those of a copy\n"
      "ui/a.chibi:7:10: a package can't build a whole `Context`, since that would reset the fields of others; change single fields, or those of a copy\n" },
    { "a macro reads the context of its package first", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { style: int = 1, depth: int = 6 }\n"
      "fn go() {\n"
      "    $ui.show()\n"
      "    $ui.with(77, $code { $ui.show() })\n"
      "    $ui.show()\n"
      "}\n"
      "go()\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "extern \"printf\" fn say_it(format: cstring, ..) -> i32\n"
      "context { style: int = 10 }\n"
      "pub fn show() -> code => $code { _ = say_it(\"%d %d\\n\", i32(context.style), i32(context.depth)) }\n"
      "pub fn with(style: int, body: code) -> code => $code {\n"
      "    context.style = $style\n"
      "    $body\n"
      "}\n",
      "10 6\n"
      "77 6\n"
      "77 6\n" },
    { "two packages with one name", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"a/ui\"\n"
      "const other := import \"b/ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { ui.x = 5, other.y = 6 }\n"
      "_ = say(\"%d %d\\n\", i32(context.ui.x), i32(context.other.y))\n"
      "context.ui.x = 7\n"
      "context.other.y = 8\n"
      "_ = say(\"%d %d\\n\", i32(ui.get()), i32(other.get()))\n"
      "-- a/ui/a.chibi\n"
      "package ui\n"
      "context { x: int }\n"
      "pub fn get() -> int { return context.x }\n"
      "-- b/ui/a.chibi\n"
      "package ui\n"
      "context { y: int }\n"
      "pub fn get() -> int { return context.y }\n",
      "5 6\n"
      "7 8\n" },
    { "the starting context as a constant", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"ui\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "context { mine: int = 3, ui.style = 12 }\n"
      "const START := context\n"
      "const THEIRS := context.ui.style + context.mine\n"
      "_ = say(\"%d %d %d\\n\", i32(START.ui.style), i32(THEIRS), i32(ui.first()))\n"
      "-- ui/a.chibi\n"
      "package ui\n"
      "context { style: int = 1 }\n"
      "const FIRST := context.style\n"
      "pub fn first() -> int { return FIRST }\n",
      "12 15 12\n" },
};

TEST_CASE(gives_packages_contexts)
{
    REQUIRE(all_run(CONTEXTS, sizeof CONTEXTS / sizeof CONTEXTS[0]));
    return true;
}

static const Project MESSAGES[] = {
    { "messages name the package of a type", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "struct Foe { x: int }\n"
      "fn hit(foe: *foes.Foe) { foe.hp -= 1 }\n"
      "mine := Foe.{ 1 }\n"
      "hit(&mine)\n"
      "theirs: foes.Foe = mine\n"
      "n: int = theirs\n"
      "xs: [..]foes.Foe\n"
      "s: string = xs\n"
      "foes.hurt(&mine, 2)\n"
      "foes.hurt()\n"
      "foes.nothing()\n"
      "a: foes.Stack(foes.Foe) = 3\n"
      "foe := foes.Foe.{ 1 }\n"
      "foe.nothing = 3\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub struct Foe { hp: int }\n"
      "pub struct Stack($T: type) { items: [4]T }\n"
      "pub fn hurt(foe: *Foe, n: int) { foe.hp -= n; x: string = foe.* }\n",
      "main.chibi:5:5: `*Foe` and `*foes.Foe` don't mix without a conversion\n"
      "main.chibi:6:20: `Foe` and `foes.Foe` don't mix without a conversion\n"
      "main.chibi:7:10: `foes.Foe` and `int` don't mix without a conversion\n"
      "main.chibi:9:13: `[..]foes.Foe` and `string` don't mix without a conversion\n"
      "main.chibi:10:11: `*Foe` and `*foes.Foe` don't mix without a conversion\n"
      "main.chibi:11:6: wrong number of arguments: expected 2, found 0\n"
      "main.chibi:12:6: the package `foes` has no member `nothing`\n"
      "main.chibi:13:27: `untyped integer` and `foes.Stack(Foe)` don't mix without a conversion\n"
      "main.chibi:15:5: `foes.Foe` has no member `nothing`\n"
      "foes/a.chibi:4:62: `Foe` and `string` don't mix without a conversion\n" },
    { "an import inside a function", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "fn f() {\n"
      "    const foes := import \"foes\"\n"
      "    foes.hurt()\n"
      "}\n"
      "f()\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn hurt() {}\n",
      "main.chibi:2:26: an import belongs at the top level of a file, where it holds for the whole file\n" },
    { "a package that hands on others", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"engine\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "v := engine.audio.Voice.{ 3 }\n"
      "_ = say(\"%d %d %d\\n\", i32(engine.audio.play(v)), i32(engine.gfx.vec.dot(1, 2)), i32(engine.start()))\n"
      "f := engine.audio.play\n"
      "_ = say(\"%d\\n\", i32(f(v)))\n"
      "fn local(engine: int) -> int { return engine }\n"
      "_ = say(\"%d\\n\", i32(local(4)))\n"
      "-- engine/a.chibi\n"
      "package engine\n"
      "pub import \"audio\"\n"
      "pub const gfx := import \"../graphics\"\n"
      "import \"hidden\"\n"
      "pub fn start() -> int { return audio.play(.{ 1 }) + hidden.one() }\n"
      "-- engine/audio/a.chibi\n"
      "package audio\n"
      "pub struct Voice { n: int }\n"
      "pub fn play(v: Voice) -> int { return v.n * 10 }\n"
      "-- engine/hidden/a.chibi\n"
      "package hidden\n"
      "pub fn one() -> int { return 1 }\n"
      "-- graphics/a.chibi\n"
      "package graphics\n"
      "pub import \"../vec\"\n"
      "-- vec/a.chibi\n"
      "package vec\n"
      "pub fn dot(a: int, b: int) -> int { return a * b }\n",
      "30 2 11\n"
      "30\n"
      "4\n" },
    { "a package that hands on others: mistakes", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"engine\"\n"
      "x := engine.audio\n"
      "y := engine.hidden.one()\n"
      "z := engine.audio.nothing()\n"
      "-- engine/a.chibi\n"
      "package engine\n"
      "pub import \"audio\"\n"
      "import \"hidden\"\n"
      "pub import \"std/bits\"\n"
      "-- engine/b.chibi\n"
      "package engine\n"
      "pub const audio := import \"hidden\"\n"
      "-- engine/audio/a.chibi\n"
      "package audio\n"
      "pub fn play() {}\n"
      "-- engine/hidden/a.chibi\n"
      "package hidden\n"
      "pub fn one() -> int { return 1 }\n",
      "engine/b.chibi:2:11: `audio` already names an import at engine/a.chibi:2:12\n" },
    { "a package that hands on others: more mistakes", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"engine\"\n"
      "x := engine.audio\n"
      "y := engine.hidden.one()\n"
      "z := engine.audio.nothing()\n"
      "-- engine/a.chibi\n"
      "package engine\n"
      "pub import \"audio\"\n"
      "import \"hidden\"\n"
      "pub import \"std/bits\"\n"
      "-- engine/audio/a.chibi\n"
      "package audio\n"
      "pub fn play() {}\n"
      "-- engine/hidden/a.chibi\n"
      "package hidden\n"
      "pub fn one() -> int { return 1 }\n",
      "main.chibi:2:13: `audio` is a package, so it can't be used here\n"
      "main.chibi:3:13: the package `engine` imports `hidden` for itself only; import it here too, or write `pub` before that import\n"
      "main.chibi:4:19: the package `audio` has no member `nothing`\n"
      "engine/a.chibi:4:12: only the import of a folder can be public; a file that needs a package of `std/` imports it itself\n" },
    { "a folder and a built-in package with one name", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"std/bits\"\n"
      "import \"bits\"\n"
      "_ = bits.one()\n"
      "-- bits/a.chibi\n"
      "package bits\n"
      "pub fn one() -> int { return 1 }\n",
      "main.chibi:2:8: `bits` already names an import at main.chibi:1:8\n" },
    { "two folders with one name", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"a/bits\"\n"
      "import \"b/bits\"\n"
      "_ = bits.one()\n"
      "-- a/bits/a.chibi\n"
      "package bits\n"
      "pub fn one() -> int { return 1 }\n"
      "-- b/bits/a.chibi\n"
      "package bits\n"
      "pub fn one() -> int { return 1 }\n",
      "main.chibi:2:8: `bits` already names an import at main.chibi:1:8\n" },
    { "one name in C for each package", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"a\"\n"
      "import \"b\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "struct Foe { x: int }\n"
      "@noinline fn get(f: *Foe) -> int { return f.x }\n"
      "one := Foe.{ 1 }\n"
      "two := a.Foe.{ 2, 3 }\n"
      "three := b.Foe.{ 4, 5, 6 }\n"
      "_ = say(\"%d %d %d\\n\", i32(get(&one)), i32(a.get(&two)), i32(b.get(&three)))\n"
      "fn mix() -> int {\n"
      "    n := 1\n"
      "    $a.add(n)\n"
      "    n += 100\n"
      "    return n\n"
      "}\n"
      "_ = say(\"%d\\n\", i32(mix()))\n"
      "-- a/a.chibi\n"
      "package a\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "extern fn labs(n: i64) -> i64\n"
      "pub struct Foe { x: int, y: int }\n"
      "@noinline pub fn get(f: *Foe) -> int { return f.x + int(labs(-f.y)) }\n"
      "pub fn add(to: code) -> code => $code {\n"
      "    n := 10\n"
      "    n += 5\n"
      "    _ = say(\"%d %d\\n\", i32(n), i32($to))\n"
      "}\n"
      "-- b/b.chibi\n"
      "package b\n"
      "extern fn labs(n: i64) -> i64\n"
      "pub struct Foe { x: int, y: int, z: int }\n"
      "@noinline pub fn get(f: *Foe) -> int { return f.x + int(labs(-f.y)) + f.z }\n",
      "1 5 15\n"
      "15 1\n"
      "101\n" },
};

TEST_CASE(names_packages_in_messages)
{
    REQUIRE(all_run(MESSAGES, sizeof MESSAGES / sizeof MESSAGES[0]));
    return true;
}

static const Project GUARDS[] = {
    { "constants of the package decide about an import", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "const EDITOR := true\n"
      "const PLAIN: bool = !EDITOR\n"
      "const PLATFORM := target_os\n"
      "const DESKTOP := PLATFORM in .{ .linux, .macos, .windows }\n"
      "$if EDITOR { import \"editor\" }\n"
      "$if PLAIN { import \"nowhere\" }\n"
      "$if PLAIN or !DESKTOP { import \"nowhere\" } else { import \"desk\" }\n"
      "$switch PLATFORM {\n"
      "    .linux => { import \"tux\" }\n"
      "    .macos => { import \"mac\" }\n"
      "    _ => {}\n"
      "}\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d %d\\n\", i32(editor.one()), i32(desk.one()))\n"
      "-- editor/a.chibi\n"
      "package editor\n"
      "$if LATE { import \"../desk\" }\n"
      "pub fn one() -> int { return desk.one() + 1 }\n"
      "-- editor/b.chibi\n"
      "package editor\n"
      "const LATE := true\n"
      "-- desk/a.chibi\n"
      "package desk\n"
      "pub fn one() -> int { return 1 }\n"
      "-- tux/a.chibi\n"
      "package tux\n"
      "-- mac/a.chibi\n"
      "package mac\n",
      "2 1\n" },
    { "conditions that an import can't use", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "const A := B\n"
      "const B := A\n"
      "const N := 3\n"
      "$if target_os == .linux { const INNER := true } else { const INNER := true }\n"
      "$if A { import \"foes\" }\n"
      "$if N > 2 { import \"foes\" }\n"
      "$if INNER { import \"foes\" }\n"
      "$if missing { import \"foes\" }\n"
      "$if sizeof(int) == 8 { import \"foes\" }\n"
      "-- foes/a.chibi\n"
      "package foes\n",
      "main.chibi:5:16: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:6:20: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:7:20: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:8:22: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n"
      "main.chibi:9:31: an import decides which names exist, so the condition around it can use only `target_os`, `target_arch` and constants; put the import outside, and the `$if` around its uses\n" },
    { "every operator of a condition", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "const T := true\n"
      "const F := false\n"
      "$if target_os in .{ .linux, .macos, .windows } { import \"yes\" }\n"
      "$if target_os in .{} { import \"no\" }\n"
      "$if !(target_arch in .{ .x86_64, .arm64 }) { import \"no\" }\n"
      "$if T and F { import \"no\" }\n"
      "$if (T or F) and !(F and T) and T != F and F == F { import \"yes2\" }\n"
      "$if F { import \"no\" } else if T { import \"yes3\" } else { import \"no\" }\n"
      "$switch target_os {\n"
      "    .windows => { import \"no\" }\n"
      "    .linux, .macos => { import \"yes4\" }\n"
      "}\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d\\n\", i32(yes.n + yes2.n + yes3.n + yes4.n))\n"
      "-- yes/a.chibi\n"
      "package yes\n"
      "pub const n := 1\n"
      "-- yes2/a.chibi\n"
      "package yes2\n"
      "pub const n := 10\n"
      "-- yes3/a.chibi\n"
      "package yes3\n"
      "pub const n := 100\n"
      "-- yes4/a.chibi\n"
      "package yes4\n"
      "pub const n := 1000\n",
      "1111\n" },
    { "one name for a package per platform", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "$if target_os in .{ .linux, .macos } { const lib := import \"foes\" } else { const lib := import \"other\" }\n"
      "$if target_os == .windows { const lib2 := import \"foes\" } else { const lib2 := import \"other\" }\n"
      "$if target_os == .windows { const lib3 := import \"windows.h\" } else { const lib3 := import \"std/bits\" }\n"
      "fn hides(lib: int) -> int => lib\n"
      "fn after() -> int => lib.one() + lib2.one() * 10\n"
      "_ = say(\"%lld %lld %lld %d\\n\", lib.one(), after(), hides(7), i32(lib3.count_ones(u64(7))))\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "pub fn one() -> int => 1\n"
      "-- other/a.chibi\n"
      "package other\n"
      "pub fn one() -> int => 2\n",
      "1 21 7 3\n" },
    { "a C header under a condition", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "$if target_os == .windows { const own := import \"windows.h\" } else { const own := import \"own.h\" }\n"
      "$if target_os != .windows { const p := import(\"own.h\", .prefix = \"own_\") } else { const p := import(\"missing.h\", .prefix = \"own_\") }\n"
      "$if target_os == .windows { const nothing := import \"missing.h\" }\n"
      "_ = say(\"%d %d %d\\n\", own.OWN_SIZE, p.SIZE, i32(foes.size()))\n"
      "import \"foes\"\n"
      "-- own.h\n"
      "#define OWN_SIZE 7\n"
      "#define own_SIZE 8\n"
      "-- foes/a.chibi\n"
      "package foes\n"
      "$if target_os == .windows { const c := import \"windows.h\" } else { const c := import \"../own.h\" }\n"
      "pub fn size() -> int => c.OWN_SIZE * 2\n",
      "7 8 14\n" },
};

TEST_CASE(imports_under_conditions)
{
    REQUIRE(all_run(GUARDS, sizeof GUARDS / sizeof GUARDS[0]));
    return true;
}

static const Project LISTS[] = {
    { "library variables start with filled lists", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn show(xs: []int) {\n"
      "    for x in xs {\n"
      "        _ = say(\"%d \", i32(x))\n"
      "    }\n"
      "    _ = say(\"|%d\\n\", i32(xs.len))\n"
      "}\n"
      "fn show_foes(foes: []lib.Foe) {\n"
      "    for foe in foes {\n"
      "        _ = say(\"%d %.*s %d %d, \", i32(foe.hp), i32(foe.name.len), foe.name.ptr, i32(foe.spots.len), i32(if foe.spots.len != 0 then foe.spots[foe.spots.len - 1] else 0))\n"
      "    }\n"
      "    _ = say(\"|%d\\n\", i32(foes.len))\n"
      "}\n"
      "fn show_rows(rows: @soa []lib.Row) {\n"
      "    for row in rows {\n"
      "        _ = say(\"%g %d %.*s, \", f64(row.x), i32(row.on), i32(row.tag.len), row.tag.ptr)\n"
      "    }\n"
      "    _ = say(\"|%d\\n\", i32(rows.len))\n"
      "}\n"
      "show(lib.plain)\n"
      "lib.plain.push(4)\n"
      "lib.plain[0] = 9\n"
      "show(lib.plain)\n"
      "lib.plain.free()\n"
      "lib.plain.push(1)\n"
      "show(lib.plain)\n"
      "lib.typed.push_all(lib.typed[0..])\n"
      "show(lib.typed)\n"
      "lib.none.push(1)\n"
      "show(lib.none)\n"
      "lib.foes[0].spots.push(3)\n"
      "lib.foes[1].spots.push(4)\n"
      "lib.foes.push(.{ 4, \"new\", .[ 7 ] })\n"
      "_ = lib.foes.remove(1)\n"
      "show_foes(lib.foes)\n"
      "lib.nested[1].push(5)\n"
      "for xs in lib.nested {\n"
      "    show(xs)\n"
      "}\n"
      "lib.pair[1].insert(0, 3)\n"
      "show(lib.pair[1])\n"
      "if lib.maybe {\n"
      "    lib.maybe.push(7)\n"
      "    show(lib.maybe)\n"
      "}\n"
      "if lib.item is .list {\n"
      "    lib.item.list.push(3)\n"
      "    show(lib.item.list)\n"
      "}\n"
      "lib.views[1] = 5\n"
      "show(lib.views)\n"
      "lib.inner[0].push(4)\n"
      "show(lib.inner[0])\n"
      "lib.rows.push(.{ 9, true, \"last\" })\n"
      "lib.rows.x[0] = 0.5\n"
      "show_rows(lib.rows[0..])\n"
      "lib.cols.x[1] = 5\n"
      "show_rows(lib.cols[0..])\n"
      "lib.part.tag[1] = \"changed\"\n"
      "show_rows(lib.part)\n"
      "lib.wave.delays[1] = 2.5\n"
      "lib.wave.foes[0].spots.push(1)\n"
      "show_foes(lib.wave.foes)\n"
      "lib.made.push(100)\n"
      "lib.made.push(200)\n"
      "lib.made[1] = 50\n"
      "show(lib.made)\n"
      "lib.made_rows.push(.{ 1, false, \"z\" })\n"
      "lib.made_rows.push(.{ 2, true, \"y\" })\n"
      "show_rows(lib.made_rows[0..])\n"
      "lib.steps.push(.{ \"less\", fn(x) => x - 1 })\n"
      "for step in lib.steps {\n"
      "    _ = say(\"%.*s %d, \", i32(step.name.len), step.name.ptr, i32(step.run(20)))\n"
      "}\n"
      "lib.grid[1][0] = 7\n"
      "_ = say(\"%d %d %d\\n\", i32(lib.grid[1][0]), i32(lib.first.ptr == lib.FIRST[0..].ptr), i32(lib.second.ptr == lib.SECOND[0..].ptr))\n"
      "at: ?*lib.Wave = lib.root\n"
      "while at {\n"
      "    at.foes.push(.{ .hp = 1, .name = \"more\" })\n"
      "    at.delays[0] += 1\n"
      "    show_foes(at.foes)\n"
      "    _ = say(\"%g\\n\", f64(at.delays[0]))\n"
      "    at = at.next\n"
      "}\n"
      "-- lib/types.chibi\n"
      "package lib\n"
      "pub struct Foe { hp: int, name: string, spots: [..]u8 }\n"
      "pub struct Wave { foes: [..]Foe, delays: []f32, next: ?*Wave }\n"
      "pub struct Row { x: f32, on: bool, tag: string }\n"
      "pub struct Step { name: string, run: fn(int) -> int }\n"
      "pub union Item: u8 { none, list: [..]int, text: string }\n"
      "fn squares(n: int) -> [..]int {\n"
      "    xs: [..]int\n"
      "    for i in 0..n {\n"
      "        xs.push(i * i)\n"
      "    }\n"
      "    return xs\n"
      "}\n"
      "fn half(x: int) -> int => x / 2\n"
      "fn rows_of(n: int) -> @soa [..]Row {\n"
      "    rows: @soa [..]Row\n"
      "    for i in 0..n {\n"
      "        rows.push(.{ f32(i) / 2, i % 2 == 0, if i % 3 == 0 then \"a\" else \"bc\" })\n"
      "    }\n"
      "    return rows\n"
      "}\n"
      "fn chain(n: int) -> *Wave {\n"
      "    wave := c_heap.new(Wave)\n"
      "    wave.delays = c_heap.alloc(f32, 2)\n"
      "    wave.delays[0] = f32(n)\n"
      "    wave.foes.push(.{ .hp = n, .name = \"chain\" })\n"
      "    if n > 0 {\n"
      "        wave.next = chain(n - 1)\n"
      "    }\n"
      "    return wave\n"
      "}\n"
      "-- lib/variables.chibi\n"
      "package lib\n"
      "pub plain: [..]int = .[ 1, 2, 3 ]\n"
      "pub typed: [..]int = int.[ 4, 5 ]\n"
      "pub none: [..]int = .[]\n"
      "pub foes: [..]Foe = .[ .{ 1, \"bat\", .[ 1, 2 ] }, .{ 2, \"ox\", .[] }, .{ .hp = 3, .name = \"elk\" } ]\n"
      "pub nested: [..][..]int = .[ .[ 1 ], .[], .[ 2, 3 ] ]\n"
      "pub pair: [2][..]int = .[ .[ 7, 8 ], .[ 9 ] ]\n"
      "pub maybe: ?[..]int = .[ 6 ]\n"
      "pub item: Item = .{ .list = .[ 5, 5 ] }\n"
      "pub views: []int = .[ 10, 20, 30 ]\n"
      "pub inner: [][..]int = .[ .[ 1, 2 ], .[ 3 ] ]\n"
      "pub rows: @soa [..]Row = .[ .{ 1.5, true, \"one\" }, .{ 2.5, false, \"two\" } ]\n"
      "pub cols: @soa [2]Row = .[ .{ 1, true, \"x\" }, .{ 2, false, \"yy\" } ]\n"
      "pub part: @soa []Row = .[ .{ 3, true, \"p\" }, .{ 4, false, \"q\" }, .{ 5, true, \"r\" } ]\n"
      "pub wave: Wave = .{ .foes = .[ .{ 8, \"wolf\", .[ 9 ] } ], .delays = .[ 0.5, 1.5 ], .next = nil }\n"
      "pub made := squares(7)\n"
      "pub made_rows := rows_of(7)\n"
      "pub steps: [..]Step = .[ .{ \"half\", half }, .{ \"twice\", fn(x) => x * 2 } ]\n"
      "pub grid: [][2]int = .[ .[ 1, 2 ], .[ 3, 4 ], .[ 5, 6 ] ]\n"
      "pub const FIRST := int.[ 7, 8 ]\n"
      "pub const SECOND := int.[ 9, 10 ]\n"
      "pub first: []int = FIRST\n"
      "pub second: []int = SECOND\n"
      "pub root := chain(1)\n",
      "1 2 3 |3\n"
      "9 2 3 4 |4\n"
      "1 |1\n"
      "4 5 4 5 |4\n"
      "1 |1\n"
      "1 bat 3 3, 3 elk 0 0, 4 new 1 7, |3\n"
      "1 |1\n"
      "5 |1\n"
      "2 3 |2\n"
      "3 9 |2\n"
      "6 7 |2\n"
      "5 5 3 |3\n"
      "10 5 30 |3\n"
      "1 2 4 |3\n"
      "0.5 1 one, 2.5 0 two, 9 1 last, |3\n"
      "1 1 x, 5 0 yy, |2\n"
      "3 1 p, 4 0 changed, 5 1 r, |3\n"
      "8 wolf 2 1, |1\n"
      "0 50 4 9 16 25 36 100 200 |9\n"
      "0 1 a, 0.5 0 bc, 1 1 bc, 1.5 0 a, 2 1 bc, 2.5 0 bc, 3 1 a, 1 0 z, 2 1 y, |9\n"
      "half 10, twice 40, less 19, 7 1 1\n"
      "1 chain 0 0, 1 more 0 0, |2\n"
      "2\n"
      "0 chain 0 0, 1 more 0 0, |2\n"
      "1\n" },
    { "compile-time code reads and changes a library's lists", "run main.chibi", 0, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "_ = say(\"%d %d %d\\n\", i32(lib.LENGTHS), i32(lib.GROWN), i32(lib.AGAIN))\n"
      "lib.SECOND.* = \"changed\"\n"
      "lib.copy.push(\"c\")\n"
      "_ = say(\"%d %d %d %d\\n\", i32(lib.lengths(lib.names)), i32(lib.lengths(lib.same)), i32(lib.lengths(lib.copy)), i32(lib.tail[0].len))\n"
      "lib.names.push(\"d\")\n"
      "lib.names[1] = \"q\"\n"
      "_ = say(\"%d %d %d %d\\n\", i32(lib.lengths(lib.names)), i32(lib.lengths(lib.same)), i32(lib.lengths(lib.copy)), i32(lib.tail[0].len))\n"
      "-- lib/lib.chibi\n"
      "package lib\n"
      "pub const LENGTHS := count()\n"
      "pub names: [..]string = .[ \"a\", \"bb\" ]\n"
      "pub fn lengths(xs: []string) -> int {\n"
      "    n := 0\n"
      "    for x in xs {\n"
      "        n = n * 10 + x.len\n"
      "    }\n"
      "    return n\n"
      "}\n"
      "fn grown(xs: *[..]string) -> int {\n"
      "    xs.push(\"cccc\")\n"
      "    xs[0] = \"zzzzz\"\n"
      "    return lengths(xs.*)\n"
      "}\n"
      "fn all(xs: *[..]string) -> [..]string => xs.*\n"
      "fn first(xs: *[..]string, i: int) -> *string => &xs[i]\n"
      "fn cloned(xs: *[..]string) -> [..]string {\n"
      "    out: [..]string\n"
      "    out.push_all(xs.*)\n"
      "    return out\n"
      "}\n"
      "fn count() -> int => lengths(names)\n"
      "pub const GROWN := grown(&names)\n"
      "pub const AGAIN := count()\n"
      "pub const SECOND := first(&names, 1)\n"
      "pub same := all(&names)\n"
      "pub copy := cloned(&names)\n"
      "pub tail := part(&names)\n"
      "fn part(xs: *[..]string) -> []string => xs[1..]\n",
      "12 524 12\n"
      "17 17 121 7\n"
      "111 17 121 7\n" },
    { "lists that lead back to each other", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn show(a: *lib.Room) {\n"
      "    for door in a.doors {\n"
      "        _ = say(\"%d>%d \", i32(a.id), i32(door.id))\n"
      "    }\n"
      "    _ = say(\"%d %d\\n\", i32(a.numbers.len), i32(a.numbers[0]))\n"
      "}\n"
      "rooms := lib.rooms\n"
      "for room in rooms {\n"
      "    room.doors.push(rooms[0])\n"
      "    room.id += 10\n"
      "    room.numbers[0] += 1\n"
      "}\n"
      "for room in rooms {\n"
      "    show(room)\n"
      "}\n"
      "_ = say(\"%d %d\\n\", i32(lib.start.doors[0].id), i32(rooms[0] == lib.start.doors[0].doors[0]))\n"
      "-- lib/lib.chibi\n"
      "package lib\n"
      "pub struct Room { id: int, doors: [..]*Room, numbers: []int }\n"
      "fn built(n: int) -> [..]*Room {\n"
      "    rooms: [..]*Room\n"
      "    numbers := c_heap.alloc(int, n + 1)\n"
      "    for i in 0..n {\n"
      "        room := c_heap.new(Room)\n"
      "        room.id = i\n"
      "        room.numbers = numbers[i..]\n"
      "        rooms.push(room)\n"
      "    }\n"
      "    for room, i in rooms {\n"
      "        room.doors.push(rooms[(i + 1) % n])\n"
      "    }\n"
      "    return rooms\n"
      "}\n"
      "pub rooms := built(3)\n"
      "fn first() -> *Room => built(2)[0]\n"
      "pub start := first()\n",
      "10>11 10>10 4 1\n"
      "11>12 11>10 3 1\n"
      "12>10 12>10 2 1\n"
      "1 0\n" },
    { "a starting list takes memory from the allocator that is current when it grows", "run main.chibi", -6, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "level: Arena\n"
      "{\n"
      "    context.allocator = &level.allocator\n"
      "    lib.xs.push(4)\n"
      "    lib.rows.push(.{ 3, 3 })\n"
      "}\n"
      "_ = say(\"%d %d %d\\n\", i32(lib.xs.allocator == &level.allocator), i32(lib.xs.len), i32(lib.xs[3]))\n"
      "_ = say(\"%d %d %g\\n\", i32(lib.rows.allocator == &level.allocator), i32(lib.rows.len), f64(lib.rows[1].y))\n"
      "lib.ys.push(3)\n"
      "_ = say(\"%d %d\\n\", i32(lib.ys.allocator == c_heap), i32(lib.ys.len))\n"
      "lib.zs.free()\n"
      "lib.zs.allocator = &level.allocator\n"
      "lib.zs.push(3)\n"
      "_ = say(\"%d %d\\n\", i32(lib.zs.allocator == &level.allocator), i32(lib.zs.len))\n"
      "lib.ws.allocator = &level.allocator\n"
      "-- lib/lib.chibi\n"
      "package lib\n"
      "struct Row { x: int, y: f32 }\n"
      "pub xs: [..]int = .[ 1, 2, 3 ]\n"
      "pub ys: [..]int = .[ 1, 2 ]\n"
      "pub zs: [..]int = .[ 1, 2 ]\n"
      "pub ws: [..]int = .[ 1, 2 ]\n"
      "pub rows: @soa [..]Row = .[ .{ 1, 1 }, .{ 2, 2 } ]\n",
      "1 4 4\n"
      "1 3 2\n"
      "1 3\n"
      "1 1\n"
      "main.chibi:17: trap: a list with memory got another allocator\n" },
    { "lists that a constant can't hold", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"lib\"\n"
      "_ = lib.A\n"
      "-- lib/lib.chibi\n"
      "package lib\n"
      "level: Arena\n"
      "fn filled(n: int) -> [..]int {\n"
      "    xs: [..]int\n"
      "    xs.push(n)\n"
      "    return xs\n"
      "}\n"
      "fn in_level(n: int) -> [..]int {\n"
      "    xs: [..]int\n"
      "    xs.allocator = &level.allocator\n"
      "    xs.push(n)\n"
      "    return xs\n"
      "}\n"
      "struct Bag { items: [..]int = .[ 1 ] }\n"
      "pub const A: [..]int = .[ 1 ]\n"
      "const B := filled(1)\n"
      "const C: [][..]int = .[ .[ 1 ] ]\n"
      "d := filled(1)\n"
      "e := in_level(1)\n"
      "f: [..]int = .[ 1, \"x\" ]\n"
      "g := D.len\n"
      "const D: [..]int = .[ 1 ]\n",
      "lib/lib.chibi:14:32: a constant or a default can hold only an empty `[..]int`, since its elements would sit in read-only memory, which can't grow or be freed; make it a variable, or declare an array and copy that in with `push_all`\n"
      "lib/lib.chibi:15:25: a constant or a default can hold only an empty `[..]int`, since its elements would sit in read-only memory, which can't grow or be freed; make it a variable, or declare an array and copy that in with `push_all`\n"
      "lib/lib.chibi:16:7: a constant can't hold a `[..]int` that compile-time code filled, since its elements would sit in read-only memory, which can't grow or be freed; make it a variable, or return its elements as a slice, as in `xs[0..]`\n"
      "lib/lib.chibi:17:26: a constant or a default can hold only an empty `[..]int`, since its elements would sit in read-only memory, which can't grow or be freed; make it a variable, or declare an array and copy that in with `push_all`\n"
      "lib/lib.chibi:19:1: a variable can't start with a `[..]int` that compile-time code filled through an allocator of its own; let the list use the C heap, as it does if nothing sets its `allocator`\n"
      "lib/lib.chibi:20:20: `untyped string` and `int` don't mix without a conversion\n"
      "lib/lib.chibi:22:21: a constant or a default can hold only an empty `[..]int`, since its elements would sit in read-only memory, which can't grow or be freed; make it a variable, or declare an array and copy that in with `push_all`\n" },
};

TEST_CASE(starts_variables_with_lists)
{
    REQUIRE(all_run(LISTS, sizeof LISTS / sizeof LISTS[0]));
    return true;
}

static const Project PRINTS[] = {
    { "printing", "run main.chibi", 0, true,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "import \"own\"\n"
      "ada := foes.Foe.{ .name = \"Ada\", .hp = 7, .mood = .angry }\n"
      "foes.show(&ada)\n"
      "foes.log(\"{} {}\", ada, 3)\n"
      "foes.log(\"plain\")\n"
      "foes.both(4, \"{:x}\", 255)\n"
      "println(\"{} {}\", own.calc(5), own.println(1))\n"
      "-- foes/foes.chibi\n"
      "package foes\n"
      "pub enum Mood: u8 { calm, angry, _ }\n"
      "pub struct Foe { name: string, hp: int, mood: Mood }\n"
      "out: [..]u8\n"
      "pub fn show(foe: *Foe) {\n"
      "    println(\"{} {:>4} {}\", foe.name, foe.hp, foe.mood)\n"
      "    println(\"{}\", foe)\n"
      "    print(format(\"{:<8}|{:.1}\\n\", foe.name, 2.25))\n"
      "    out.println(\"{}\", foe.*)\n"
      "    print(string(out[0..]))\n"
      "    eprintln(\"done {}\", Mood(9))\n"
      "}\n"
      "pub fn log(text: string, values: ..any) {\n"
      "    print(\"log: \")\n"
      "    println(text, ..values)\n"
      "}\n"
      "pub fn both(x: $T, text: string, values: ..any) {\n"
      "    log(\"{} {}\", x, T)\n"
      "    log(text, ..values)\n"
      "}\n"
      "-- own/own.chibi\n"
      "package own\n"
      "pub fn println(n: int) -> int => n + 1\n"
      "fn format(n: int) -> int => n * 2\n"
      "pub fn calc(n: int) -> int {\n"
      "    print(\"calc {}\\n\", n)\n"
      "    return println(n) + format(n)\n"
      "}\n",
      "Ada    7 angry\n"
      "{ .name = \"Ada\", .hp = 7, .mood = .angry }\n"
      "Ada     |2.2\n"
      "{ .name = \"Ada\", .hp = 7, .mood = .angry }\n"
      "done Mood(9)\n"
      "log: { .name = \"Ada\", .hp = 7, .mood = .angry } 3\n"
      "log: plain\n"
      "log: 4 int\n"
      "log: ff\n"
      "calc 5\n"
      "16 2\n" },
    { "texts that a package prints", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"foes\"\n"
      "foes.log(\"{} {}\", 3)\n"
      "foes.both(4, \"{:x}\", 2.5)\n"
      "foes.log(\"{}\", 3, 4)\n"
      "-- foes/foes.chibi\n"
      "package foes\n"
      "pub fn log(text: string, values: ..any) {\n"
      "    println(text, ..values)\n"
      "}\n"
      "pub fn both(x: $T, text: string, values: ..any) {\n"
      "    log(\"{} {}\", x, T)\n"
      "    log(text, ..values)\n"
      "}\n",
      "main.chibi:2:10: the mark `{}` has no value; the call gives only 1\n"
      "main.chibi:3:22: `{:x}` prints a whole number in another base, and `f32` isn't one\n"
      "main.chibi:4:19: the text has no mark, such as `{}`, for this value\n" },
};

TEST_CASE(prints_in_packages)
{
    REQUIRE(all_run(PRINTS, sizeof PRINTS / sizeof PRINTS[0]));
    return true;
}

static const Project FOLDERS[] = {
    { "a folder of three files", "run shooter", 0, false,
      "-- shooter/foe.chibi\n"
      "struct Foe {\n"
      "    hp: int = 10,\n"
      "}\n"
      "\n"
      "fn hurt(foe: *Foe, damage: int) {\n"
      "    foe.hp -= damage\n"
      "    nhurt += 1\n"
      "}\n"
      "-- shooter/main.chibi\n"
      "extern fn printf(format: cstring, ..) -> i32\n"
      "\n"
      "foe := Foe.{ .hp = 20 }\n"
      "foe.hurt(3)\n"
      "foe.hurt(4)\n"
      "_ = printf(\"%d %d %d\\n\", i32(foe.hp), i32(nhurt), i32(WAVES))\n"
      "-- shooter/waves.chibi\n"
      "const WAVES := 5\n"
      "nhurt := 0\n",
      "13 2 5\n" },
    { "a slash at the end, and arguments", "run shooter/ one two", 0, false,
      "-- shooter/main.chibi\n"
      "import \"std/os\"\n"
      "extern fn puts(s: cstring) -> i32\n"
      "\n"
      "for a in os.args {\n"
      "    _ = puts(a)\n"
      "}\n"
      "-- shooter/zero.chibi\n"
      "const Z := 0\n",
      "shooter/\n"
      "one\n"
      "two\n" },
    { "the code is in the last file", "run shooter", 0, false,
      "-- shooter/a.chibi\n"
      "extern fn printf(format: cstring, ..) -> i32\n"
      "score := 7\n"
      "-- shooter/b.chibi\n"
      "fn show(n: int) {\n"
      "    _ = printf(\"%d\\n\", i32(n))\n"
      "}\n"
      "-- shooter/z.chibi\n"
      "bonus := score * 2\n"
      "show(bonus)\n",
      "14\n" },
    { "two files with code", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "_ = puts(\"a\")\n"
      "_ = puts(\"b\")\n"
      "-- shooter/b.chibi\n"
      "fn f() {}\n"
      "_ = puts(\"c\")\n"
      "_ = puts(\"d\")\n"
      "f()\n",
      "shooter/b.chibi:2:1: the program starts in `shooter/a.chibi`, so this file can't have code at its top level\n" },
    { "no code, but an exported main and variables", "run shooter", 0, false,
      "-- shooter/a.chibi\n"
      "extern fn printf(format: cstring, ..) -> i32\n"
      "counter := 3\n"
      "-- shooter/b.chibi\n"
      "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
      "    counter += 1\n"
      "    _ = printf(\"%d\\n\", i32(counter))\n"
      "    return 0\n"
      "}\n",
      "4\n" },
    { "no code at all", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "fn f() {}\n"
      "-- shooter/b.chibi\n"
      "x := 5\n",
      "chibi: no file of the program has code at its top level, and none has an `export fn main`\n" },
    { "the only code is a block for a macro", "run shooter", 0, false,
      "-- shooter/a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "fn twice(body: code) -> code {\n"
      "    return $code {\n"
      "        $body\n"
      "        $body\n"
      "    }\n"
      "}\n"
      "$assert(sizeof(int) == 8)\n"
      "-- shooter/b.chibi\n"
      "$twice($code {\n"
      "    _ = puts(\"hi\")\n"
      "})\n",
      "hi\n"
      "hi\n" },
    { "the only code is a macro's own", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "fn greet() -> code {\n"
      "    return $code {\n"
      "        _ = puts(\"hi\")\n"
      "    }\n"
      "}\n"
      "-- shooter/b.chibi\n"
      "$greet()\n",
      "shooter/a.chibi:4:9: a program of several files starts with the one that has code at its top level; code that a macro places doesn't count\n" },
    { "a block for a macro beside code", "run shooter", 0, false,
      "-- shooter/a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "fn declares(body: code) -> code {\n"
      "    return $code {\n"
      "        fn made() {\n"
      "            $body\n"
      "        }\n"
      "    }\n"
      "}\n"
      "$declares($code {\n"
      "    _ = puts(\"made\")\n"
      "})\n"
      "-- shooter/b.chibi\n"
      "made()\n",
      "made\n" },
    { "the current folder", "run .", 0, false,
      "-- a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "-- b.chibi\n"
      "_ = puts(\"here\")\n",
      "here\n" },
    { "a folder without chibi files", "run shooter", 1, false,
      "-- shooter/a.txt\n"
      "nothing\n",
      "chibi: shooter: the folder holds no `.chibi` files\n" },
    { "a folder that isn't there", "run shooter", 1, false,
      "-- a.txt\n"
      "nothing\n",
      "chibi: shooter: cannot open\n" },
    { "a folder that imports packages", "run game/shooter", 0, false,
      "-- game/shooter/main.chibi\n"
      "import \"enemies\"\n"
      "import \"../ui\"\n"
      "extern fn puts(s: cstring) -> i32\n"
      "\n"
      "foe: enemies.Foe\n"
      "foe.hurt()\n"
      "ui.draw()\n"
      "show()\n"
      "-- game/shooter/show.chibi\n"
      "import \"enemies\"\n"
      "\n"
      "fn show() {\n"
      "    foe: enemies.Foe\n"
      "    foe.hurt()\n"
      "}\n"
      "-- game/shooter/enemies/foe.chibi\n"
      "package enemies\n"
      "import \"../../ui\"\n"
      "\n"
      "pub struct Foe { hp: int }\n"
      "\n"
      "pub fn hurt(foe: *Foe) {\n"
      "    ui.draw()\n"
      "}\n"
      "-- game/ui/ui.chibi\n"
      "package ui\n"
      "extern fn puts(s: cstring) -> i32\n"
      "\n"
      "pub fn draw() {\n"
      "    _ = puts(\"draw\")\n"
      "}\n",
      "draw\n"
      "draw\n"
      "draw\n" },
    { "a package that imports the program", "run shooter", 1, false,
      "-- shooter/main.chibi\n"
      "import \"enemies\"\n"
      "enemies.f()\n"
      "-- shooter/enemies/foe.chibi\n"
      "package enemies\n"
      "import \"..\"\n"
      "pub fn f() {}\n",
      "shooter/enemies/foe.chibi:2:8: a package can't import `shooter`, which holds the program itself; move what both need to a package of its own\n" },
    { "a program that imports its own folder", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \".\"\n"
      "import \"enemies\"\n"
      "enemies.f()\n"
      "-- enemies/foe.chibi\n"
      "package enemies\n"
      "pub fn f() {}\n",
      "main.chibi:1:8: a program can't import its own folder; its files see each other when you run the folder, as in `chibi run .`\n" },
    { "a package with code", "run main.chibi", 1, false,
      "-- main.chibi\n"
      "import \"enemies\"\n"
      "enemies.f()\n"
      "-- enemies/foe.chibi\n"
      "package enemies\n"
      "extern fn puts(s: cstring) -> i32\n"
      "pub fn f() {}\n"
      "_ = puts(\"no\")\n"
      "_ = puts(\"no\")\n"
      "-- enemies/goo.chibi\n"
      "package enemies\n"
      "_ = puts(\"no\")\n",
      "enemies/foe.chibi:4:1: the program starts in `main.chibi`, so this file can't have code at its top level\n"
      "enemies/goo.chibi:2:1: the program starts in `main.chibi`, so this file can't have code at its top level\n" },
    { "code beside an exported main", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
      "    return 0\n"
      "}\n"
      "-- shooter/b.chibi\n"
      "x := 5\n"
      "x += 1\n",
      "shooter/a.chibi:1:11: the program starts with the code at the top level of `shooter/b.chibi`, so it can't declare `main`\n" },
    { "a build needs another name than the folder", "build shooter", 1, false,
      "-- shooter/a.chibi\n"
      "x := 5\n"
      "x += 1\n",
      "chibi: shooter: a folder has this name, so name the program with -o\n" },
    { "a build of the current folder", "build .", 0, false,
      "-- a.chibi\n"
      "x := 5\n"
      "x += 1\n",
      "" },
    { "a build of files in any order", "build -o out lib.chibi main.chibi", 0, false,
      "-- lib.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "fn say() {\n"
      "    _ = puts(\"x\")\n"
      "}\n"
      "-- main.chibi\n"
      "say()\n",
      "x\n" },
    { "a build of a folder and a file", "build -o out lib main.chibi", 0, false,
      "-- lib/a.chibi\n"
      "fn f() {}\n"
      "-- lib/b.chibi\n"
      "fn g() {}\n"
      "-- main.chibi\n"
      "f()\n"
      "g()\n",
      "" },
    { "a file that isn't chibi", "build a.txt", 1, false,
      "-- a.txt\n"
      "nothing\n",
      "chibi: name the program with -o\n" },
    { "a mistake in one file", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "fn f( {}\n"
      "-- shooter/b.chibi\n"
      "f()\n",
      "shooter/a.chibi:1:7: expected a parameter name\n" },
    { "a variable in a file without code", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "import \"std/os\"\n"
      "extern fn puts(s: cstring) -> i32\n"
      "name := os.args.len\n"
      "-- shooter/b.chibi\n"
      "_ = puts(\"hi\")\n",
      "shooter/a.chibi:3:12: `args` gets its value when the program runs, so compile-time code can't use it\n" },
    { "branches with code in two files", "run shooter", 1, false,
      "-- shooter/a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "$if target_os == .macos {\n"
      "    _ = puts(\"mac\")\n"
      "}\n"
      "-- shooter/b.chibi\n"
      "$if target_os == .linux {\n"
      "    _ = puts(\"linux\")\n"
      "}\n",
      "shooter/b.chibi:2:5: the program starts in `shooter/a.chibi`, so this file can't have code at its top level\n" },
    { "a loop that makes code", "run shooter", 0, false,
      "-- shooter/a.chibi\n"
      "extern fn puts(s: cstring) -> i32\n"
      "-- shooter/b.chibi\n"
      "$for i in 0..2 {\n"
      "    _ = puts(\"again\")\n"
      "}\n",
      "again\n"
      "again\n" },
    { "type parameters named only inside a type or a length", "run shooter", 0, false,
      "-- shooter/a.chibi\n"
      "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
      "fn dbl(x: int) -> int => 2 * x\n"
      "c := Cell(int, dbl).{ .v = 21 }\n"
      "b := Box(int).{ .v = 7 }\n"
      "xs := i32.[ 1, 2, 3 ]\n"
      "grid: [2][3]i32\n"
      "_ = say(\"%lld %lld %lld %lld\\n\", open(&b), turn(&c), count(xs), cells(&grid))\n"
      "-- shooter/b.chibi\n"
      "fn open(b: *Box($T)) -> T => b.v\n"
      "fn turn(c: *Cell($T, $mix)) -> T => mix(c.v)\n"
      "-- shooter/c.chibi\n"
      "fn count(xs: [$n]i32) -> int => n\n"
      "fn cells(xs: *[$n][$m]i32) -> int => n * m\n"
      "-- shooter/d.chibi\n"
      "struct Cell($T: type, $mix: fn(T) -> T) { v: T }\n"
      "struct Box($T: type) { v: T }\n",
      "7 42 3 6\n" },
};

TEST_CASE(runs_folders)
{
    REQUIRE(all_run(FOLDERS, sizeof FOLDERS / sizeof FOLDERS[0]));
    return true;
}

TEST_SUITE(packages_tests)
{
    setenv("XDG_CACHE_HOME", "/dev/null", 1);
    if (CHIBI_TEST_CC) {
        setenv("CC", CHIBI_TEST_CC, 1);
    }
    RUN_TEST_CASE(refuses_imports);
    RUN_TEST_CASE(names_what_packages_share);
    RUN_TEST_CASE(finds_methods_of_packages);
    RUN_TEST_CASE(places_code_of_packages);
    RUN_TEST_CASE(gives_packages_contexts);
    RUN_TEST_CASE(names_packages_in_messages);
    RUN_TEST_CASE(imports_under_conditions);
    RUN_TEST_CASE(starts_variables_with_lists);
    RUN_TEST_CASE(prints_in_packages);
    RUN_TEST_CASE(runs_folders);
}
