import re
import subprocess
import sys

debugger = sys.argv[1]
program = sys.argv[2]
host = sys.argv[3]

ADDR = r"0x[0-9a-f]+"
TRAPS = r"(SIGILL|SIGTRAP|EXC_BREAKPOINT|EXC_BAD_INSTRUCTION)"


def run(args):
    return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120).stdout


def gdb(function, commands, source="debug.chibi"):
    args = [program, "-nx", "-batch", "-ex", "set debuginfod enabled off", "-ex", "set breakpoint pending on"]
    for c in commands:
        args += ["-ex", c]
    return run(args + ["--args", host, source, function])


def lldb(function, commands, on_crash, source="debug.chibi"):
    args = [program, "-b", "-o", "settings set plugin.jit-loader.gdb.enable on"]
    for c in commands:
        args += ["-o", c]
    for c in on_crash:
        args += ["-k", c]
    return run(args + ["--", host, source, function])


def frame(function, line):
    return rf"JIT\({ADDR}\)`{function}(\([^)]*\))? at debug\.chibi:{line}"


PERF_MAP = (
    "the perf map names the functions",
    r"perf map: [0-9a-f]+ [0-9a-f]+ fib\nperf map: [0-9a-f]+ [0-9a-f]+ sum\nperf map: [0-9a-f]+ [0-9a-f]+ run\n",
)

checks = []
if debugger == "gdb":
    out = gdb("run", ["break debug.chibi:5", "run", "bt", "next", "next", "finish", "delete", "continue"])
    checks += [
        ("a breakpoint on a chibi line stops there", r"Breakpoint 1, fib \(n=2\) at debug\.chibi:5", out),
        ("the backtrace walks through every JIT frame", rf"#0  fib \(n=2\) at debug\.chibi:5\n#1  {ADDR} in sum \(limit=10\) at debug\.chibi:13\n#2  {ADDR} in run \(\) at debug\.chibi:19\n#3  {ADDR} in main ", out),
        ("next steps over a call to the following line", r"\n6\s+b := fib\(n - 2\)\n7\s+return a \+ b\n", out),
        ("finish returns to the caller's line", rf"7\s+return a \+ b\n(Run till exit from #0 +fib \(n=2\) at debug\.chibi:7\n)?{ADDR} in sum \(limit=10\) at debug\.chibi:13\n", out),
        ("the program runs to its end", r"run returned 88", out),
        PERF_MAP + (out,),
    ]
    out = gdb("boom", ["run", "bt"])
    checks += [
        ("a trap stops at the line of the check that failed", rf"Program received signal {TRAPS}.*\n({ADDR} in )?cube \(x=4000000000\) at debug\.chibi:23\n", out),
        ("the backtrace from a trap reaches main", rf"#1  {ADDR} in boom \(\) at debug\.chibi:29\n#2  {ADDR} in main ", out),
    ]
    out = gdb("inspect", ["break debug.chibi:42", "run", "info args", "info locals", "whatis scale", "bt 2"])
    checks += [
        ("parameters show their values", r"\nn = 7\nscale = -3\n", out),
        ("locals show their values", r"\ncount = 11\nsmall = 200 '\\310'\nok = true\nmode = busy\n", out),
        ("types keep their chibi names", r"\ntype = i32\n", out),
        ("the backtrace shows the arguments", r"locals \(n=7, scale=-3\) at debug\.chibi:42", out),
    ]
    out = gdb("run", ["break types.chibi:17", "run", "print k", "print at", "print scale", "print p", "print xs", "print name", "print part.len", "print *q", "print mode", "print total"], "types.chibi")
    checks += [
        ("a struct parameter and a float show their values", r"\$1 = 10\n\$2 = \{x = 7, y = 8\}\n\$3 = 1\.5\n", out),
        ("a struct and an array show their values", r"\$4 = \{x = 5, y = -4\}\n\$5 = \{1, 2, 3\}\n", out),
        ("a string and a slice show their values", rf"\$6 = \{{ptr = {ADDR} \"chibi.*, len = 5\}}\n\$7 = 2\n", out),
        ("a pointer, an enum and an int show their values", r"\$8 = \{x = 5, y = -4\}\n\$9 = busy\n\$10 = 38\n", out),
    ]
    out = gdb("values", ["break types.chibi:36", "run", "print seen", "print v->i", "print seen.flags", "print flags"], "types.chibi")
    checks += [
        ("unnamed members show their fields", r"\$1 = \{kind = 3 '\\003', \{i = 42, f = [^}]*\}, \{low = 5, flags = -2\}\}\n\$2 = 41\n\$3 = -2\n", out),
        ("a packed struct shows its fields", r"\$4 = \{wide = true, mode = busy, scale = 9 [^}]*\}\n", out),
    ]
    out = gdb("walks", ["break types.chibi:66", "run", "print w.at", "print w.pace", "print w.name", "print w.steps"], "types.chibi")
    checks += [
        ("a struct split into registers and memory shows its fields", rf"\$1 = \{{x = 55, y = <optimized out>\}}\n\$2 = \{{15, 1\.5, <optimized out>\}}\n\$3 = \{{ptr = {ADDR} \"ada.*, len = 3\}}\n\$4 = 10 ", out),
    ]
    out = gdb("changes", ["break types.chibi:87", "run", "print context", "print context.pace"], "types.chibi")
    checks += [
        ("a changed context shows its fields", rf"\$1 = \{{\{{depth = 5, pace = 1\.5\}}, \{{name = \{{ptr = {ADDR} \"ada.*, len = 3\}}\}}, \{{allocator = {ADDR}\}}\}}\n\$2 = 1\.5\n", out),
    ]
    out = gdb("guards", ["break types.chibi:102", "run", "print *guard", "print left", "print kept", "print by.present"], "types.chibi")
    checks += [
        ("optionals show their value and whether it is present", rf"\$1 = \{{hp = \{{value = 2, present = true\}}, name = \{{value = \{{ptr = {ADDR} \"bob\", len = 3\}}, present = true\}}, .*\n\$2 = \{{value = 7, present = true\}}\n(.*\n)*\$4 = true\n", out),
        ("a value that can fail shows its error by name", r"level = \{value = 0, error = broken\}\}\n(.*\n)*\$3 = \{value = 0, error = broken\}\n", out),
    ]
    out = gdb("decides", ["break types.chibi:121", "run", "print *next", "print next->tag", "print next->hit", "print kept.hit.damage"], "types.chibi")
    checks += [
        ("a tagged union shows its live member by name", r"\$1 = \{tag = hit, \{hit = \{damage = 41, crit = false\}, walk = [^}]*\}\}\n\$2 = hit\n\$3 = \{damage = 41, crit = false\}\n\$4 = 42\n", out),
    ]
else:
    out = lldb("run", ["breakpoint set --file debug.chibi --line 5", "run", "bt", "next", "next", "finish", "breakpoint delete -f", "continue"], [])
    checks += [
        ("a breakpoint on a chibi line stops there", rf"stop reason = breakpoint 1\.1\n +frame #0: {ADDR} {frame('fib', 5)}\n", out),
        ("the backtrace walks through every JIT frame", rf"\* frame #0: {ADDR} {frame('fib', 5)}\n +frame #1: {ADDR} {frame('sum', 13)}\n +frame #2: {ADDR} {frame('run', 19)}\n +frame #3: {ADDR} [^`\n]+`main", out),
        ("next steps over a call to the following line", rf"stop reason = step over\n +frame #0: {ADDR} {frame('fib', 6)}\n(.*\n)*?.*stop reason = step over\n +frame #0: {ADDR} {frame('fib', 7)}\n", out),
        ("finish returns to the caller's line", rf"stop reason = step out\n +frame #0: {ADDR} {frame('sum', 13)}\n", out),
        ("the program runs to its end", r"run returned 88", out),
        PERF_MAP + (out,),
    ]
    out = lldb("boom", ["run"], ["bt", "process kill"])
    checks += [
        ("a trap stops at the line of the check that failed", rf"stop reason = [^\n]*{TRAPS}[^\n]*\n +frame #0: {ADDR} {frame('cube', 23)}\n", out),
        ("the backtrace from a trap reaches main", rf"frame #1: {ADDR} {frame('boom', 29)}\n +frame #2: {ADDR} [^`\n]+`main", out),
    ]
    out = lldb("inspect", ["breakpoint set --file debug.chibi --line 42", "run", "frame variable"], [])
    checks += [
        ("parameters show their values", r"\(int\) n = 7\n\(i32\) scale = -3\n", out),
        ("locals show their values", r"\(int\) count = 11\n\(u8\) small = '\\xc8'\n\(bool\) ok = true\n\(Mode\) mode = busy\n", out),
    ]
    out = lldb("run", ["breakpoint set --file types.chibi --line 17", "run", "frame variable", "expression *q"], [], "types.chibi")
    checks += [
        ("a struct parameter and a float show their values", r"\(int\) k = 10\n\(Point\) at = \{\n  x = 7\n  y = 8\n\}\n\(f64\) scale = 1\.5\n", out),
        ("a struct and an array show their values", r"\(Point\) p = \{\n  x = 5\n  y = -4\n\}\n\(int\[3\]\) xs = \(\[0\] = 1, \[1\] = 2, \[2\] = 3\)\n", out),
        ("a string and a slice show their values", rf"\(string\) name = \(ptr = \"chibi\", len = 5\)\n.*part = \{{\n  ptr = {ADDR}\n  len = 2\n\}}\n", out),
        ("a pointer, an enum and an int show their values", r"\(Mode\) mode = busy\n\(int\) total = 38\n(.*\n)*.*\(Point\) \$0 = \{\n  x = 5\n  y = -4\n\}", out),
    ]
    out = lldb("walks", ["breakpoint set --file types.chibi --line 66", "run", "frame variable w.at.x w.pace w.name w.steps"], [], "types.chibi")
    checks += [
        ("a struct split into registers and memory shows its fields", r"\(i32\) w\.at\.x = 55\n\(f32\[3\]\) w\.pace = \(\[0\] = 15, \[1\] = 1\.5, [^)]*\)\n\(string\) w\.name = \(ptr = \"ada\", len = 3\)\n\(u8\) w\.steps = '\\n'\n", out),
    ]
    out = lldb("guards", ["breakpoint set --file types.chibi --line 102", "run", "frame variable left.value left.present guard->hp.value kept.error"], [], "types.chibi")
    checks += [
        ("optionals and values that can fail show their parts", r"\(i32\) left\.value = 7\n\(bool\) left\.present = true\n\(int\) guard->hp\.value = 2\n\(error\) kept\.error = broken\n", out),
    ]
    out = lldb("decides", ["breakpoint set --file types.chibi --line 121", "run", "frame variable next->tag kept.tag"], [], "types.chibi")
    checks += [
        ("a tagged union shows its live member by name", r"\(Kind\) next->tag = hit\n\(Kind\) kept\.tag = hit\n", out),
    ]
    out = lldb("changes", ["breakpoint set --file types.chibi --line 87", "run", "frame variable context.depth context.pace context.name"], [], "types.chibi")
    checks += [
        ("a changed context shows its fields", r"\(int\) context\.depth = 5\n\(f32\) context\.pace = 1\.5\n\(string\) context\.name = \(ptr = \"ada\", len = 3\)\n", out),
    ]

failed = 0
for name, pattern, text in checks:
    ok = re.search(pattern, text) is not None
    failed += not ok
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        print(text)
print(f"{debugger}: {len(checks) - failed} of {len(checks)} checks passed")
sys.exit(1 if failed else 0)
