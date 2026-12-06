#!/usr/bin/env python3
"""Tests for the Fabric (.fab) language frontend."""
import ctypes
import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CFABRIC = os.path.join(ROOT, "cfabric")
LIB_PATH = os.path.join(ROOT, "libcfabric.dylib")


def test_cli():
    code = """
even_sum(n: i32) -> i32 =
    0..n
    | keep where it % 2 == 0
    | sum

main() -> i32:
    s := even_sum(10)
    if s != 20:
        return 1
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab CLI pipeline (0..n | keep where it % 2 == 0 | sum)")


def test_libcfabric():
    lib = ctypes.CDLL(LIB_PATH)
    lib.cf_compile_fab.argtypes = [ctypes.c_char_p]
    lib.cf_compile_fab.restype = ctypes.c_int
    lib.cf_get_fn.argtypes = [ctypes.c_char_p]
    lib.cf_get_fn.restype = ctypes.c_void_p

    src = b"""
add_mul(a: i32, b: i32, c: i32) -> i32 = a * b + c

even_sum(n: i32) -> i32 =
    0..n
    | keep where it % 2 == 0
    | sum
"""
    rc = lib.cf_compile_fab(src)
    assert rc == 0, "cf_compile_fab failed"

    add_mul = ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, ctypes.c_int32)(
        lib.cf_get_fn(b"add_mul")
    )
    assert add_mul(3, 4, 5) == 17

    even_sum = ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_int32)(lib.cf_get_fn(b"even_sum"))
    assert even_sum(10) == 20
    print("  [PASS] libcfabric cf_compile_fab() + cf_get_fn()")


def test_natural_types():
    code = """
# Natural types, optional annotations, built-in printf, and struct
struct Point
    x: float
    y: float

add_mul(a, b, c) = a * b + c

even_sum(n) =
    0..n
    | keep where it % 2 == 0
    | sum

main():
    r1 := add_mul(3, 4, 5)
    r2 := even_sum(10)
    if r1 != 17:
        return 1
    if r2 != 20:
        return 2
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab natural types (int, float, # comments, optional : type & -> ret, struct)")


def test_loops():
    code = """
main():
    total := 0
    for i in 1..=5
        if i == 3:
            skip
        total = total + i
    rem := 3
    while rem > 0
        total = total + 10
        rem = rem - 1
    if total != 42:
        return 1
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab loops (for i in 1..=5, skip, while)")


def test_modules():
    with tempfile.TemporaryDirectory() as d:
        mod_dir = os.path.join(d, "math_mod")
        os.makedirs(mod_dir)
        with open(os.path.join(mod_dir, "ops.fab"), "w") as f:
            f.write("pub add_one(x) = x + 1\n")
        main_path = os.path.join(d, "main.fab")
        with open(main_path, "w") as f:
            f.write("use math_mod.ops (add_one as inc)\n\nmain():\n    if inc(41) != 42:\n        return 1\n    return 0\n")
        res = subprocess.run([CFABRIC, main_path], cwd=d, capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    print("  [PASS] .fab modules & imports (use math_mod.ops (add_one as inc))")


def test_destructuring():
    code = """
main():
    [a, _, c] := [10, 20, 32]
    if a + c != 42:
        return 1
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab destructuring ([a, _, c] := [10, 20, 32])")


def test_enum():
    code = """
enum ParseError
    EmptyInput
    NegativePoints(value: int)

main():
    e1: ParseError = EmptyInput
    e2: ParseError = NegativePoints(7)
    if e1.tag != ParseError_TAG_EmptyInput:
        return 1
    if e2.u.NegativePoints.value != 7:
        return 2
    when e2
        EmptyInput -> return 3
        NegativePoints(v) -> return v - 7
    return 4
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab tagged-union enum (EmptyInput, NegativePoints(value: int))")


def test_result():
    code = """
check_pos(x: int) -> Result[int]:
    if x < 0:
        return err("negative")
    return ok(x * 2)

main():
    r1: Result[int] = check_pos(21)
    r2: Result[int] = check_pos(-3)
    when r1
        ok(v) ->
            if v != 42:
                return 1
        err(_) -> return 2
    when r2
        ok(_) -> return 3
        err(_) -> return 0
    return 4
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab Result[int] (ok/err + when ok(v)/err(_))")


def test_struct_with():
    code = """
struct Point
    x: int
    y: int

main():
    p1: Point = Point(3, 4)
    p2: Point = p1 with (x: 10)
    if p2.x != 10 or p2.y != 4:
        return 1
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab struct constructor & with (Point(3, 4), p1 with (x: 10))")


def test_lists():
    code = """
sum_doubled_evens(nums: [int]) -> int =
    nums
    | keep where it % 2 == 0
    | map(it * 2)
    | sum

main():
    nums: [int] = [1, 2, 3, 4]
    if nums.len != 4 or nums.data[1] != 2:
        return 1
    if sum_doubled_evens(nums) != 12:
        return 2
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab list literal & pipeline (nums | keep where it % 2 == 0 | map(it * 2) | sum)")


def test_forth_word_factoring():
    code = """
is_even(x) -> bool = x % 2 == 0
double_val(x) = x * 2

sum_doubled(nums: [int]) -> int =
    nums
    | keep where is_even(it)
    | map(double_val(it))
    | sum

main():
    nums: [int] = [1, 2, 3, 4]
    if sum_doubled(nums) != 12:
        return 1
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab Forth-style word factoring (is_even(it) | map(double_val(it)) | sum)")


def test_inline_test_block():
    code = """
is_even(n: int) -> bool = n % 2 == 0

test "is_even works"
    assert is_even(4)
    assert not is_even(3)

main():
    return _fab_test_0()
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab inline test block & assert")


def test_table_cases():
    code = """
add_mul(a, b, c) = a * b + c

test "add_mul across inputs"
    cases
        a  | b  | c  | want
        3  | 4  | 5  | 17
        0  | 10 | 2  | 2
        -2 | 3  | 10 | 4
    do
        assert add_mul(a, b, c) == want

main():
    return _fab_test_0()
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab table-driven test (cases ... do)")


def test_when_guards():
    code = """
check(x: int) -> Result[int]:
    return ok(x)

main():
    r: Result[int] = check(42)
    when r
        ok(v) if v > 10 -> return 0
        ok(_) -> return 1
        err(_) -> return 2
    return 3
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab when guards (ok(v) if v > 10 -> ...)")


def test_defer_comptime():
    code = """
extern malloc(sz: u64) -> *u8
extern free(p: *u8)

main():
    buf := malloc(64)
    defer free(buf)
    x := comptime 20 + 22
    if x != 42:
        return 1
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab defer & comptime (defer free(buf), comptime 20 + 22)")


def test_stack():
    code = """
main():
    s: stack[int] = stack()
    s.push(10)
    s.push(20)
    s.swap()
    s.dup()
    if s.len != 3:
        return 1
    if s.data[0] != 20 or s.data[1] != 10 or s.data[2] != 10:
        return 2
    s.drop()
    if s.len != 2:
        return 3
    return 0
"""
    with tempfile.NamedTemporaryFile(suffix=".fab", mode="w", delete=False) as f:
        f.write(code)
        path = f.name
    try:
        res = subprocess.run([CFABRIC, path], capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, f"cfabric failed: {res.stderr}"
    finally:
        os.unlink(path)
    print("  [PASS] .fab Forth-style stack (push, swap, dup, drop, len)")


if __name__ == "__main__":
    test_cli()
    test_libcfabric()
    test_natural_types()
    test_loops()
    test_modules()
    test_destructuring()
    test_enum()
    test_result()
    test_struct_with()
    test_lists()
    test_forth_word_factoring()
    test_inline_test_block()
    test_defer_comptime()
    test_stack()
