# Fabric (`.fab`) Current Syntax Reference

This document describes the syntax currently implemented and verified in [src/fab_lexer.c](file:///Users/lasarux/ai/projects/compilers/cfabric/src/fab_lexer.c) and [src/fab_synth.c](file:///Users/lasarux/ai/projects/compilers/cfabric/src/fab_synth.c).

---

## 1. Comments & Blocks
- **Line comments:** `# ...` or `// ...`
- **Indentation:** Blocks after `:` or `=` are indentation-based (no `{ }` braces or semicolons).

---

## 2. Types
| Fabric | C-ABI Equivalent |
|---|---|
| `int` | `int64_t` (default for unannotated params) |
| `float` | `double` |
| `str`, `cstr` | `const char *` |
| `bool` | `bool` |
| `void` | `void` |
| `i8`, `i16`, `i32`, `i64` | `int8_t`..`int64_t` |
| `u8`, `u16`, `u32`, `u64` | `uint8_t`..`uint64_t` |
| `f32`, `f64` | `float`, `double` |
| `*T` | `T * restrict` |
| `[T]` | List struct `{ T *data; int64_t len; }` |
| `T?` | Optional struct `{ bool has_val; T val; }` |
| `Result[T]` / `Result[T, E]` | Result struct `{ bool is_ok; T ok_val; E err_val; }` |

---

## 3. Functions & Built-ins
- **Expression-bodied:**
  ```fab
  add_mul(a, b, c) = a * b + c
  is_even(x: int) -> bool = x % 2 == 0
  ```
- **Block-bodied & default arguments:**
  ```fab
  print_primes(count: int, start: int = 2):
      ...
  ```
- **External C-ABI:**
  ```fab
  extern puts(s: cstr) -> i32
  ```
- **Built-in helpers:** `printf(...)`, `print(msg)`, `print_inline(msg)`.

---

## 4. Variables & Operators
- **Type-inferred local:** `x := 10`
- **Explicitly typed local:** `e: ParseError = EmptyInput`
- **List destructuring:** `[a, _, c] := [10, 20, 32]`
- **Operators:** `+`, `-`, `*`, `/`, `%`, `++`, `--`, `+=`, `-=`, `*=`, `/=`, `==`, `!=`, `<`, `<=`, `>`, `>=`, `!`, `not`, `and`, `or`, `bitor`.

---

## 5. Control Flow & Loops
- **`if`:**
  ```fab
  if x > 0:
      return 1
  ```
- **`for` ranges (`..` exclusive, `..=` inclusive):**
  ```fab
  for i in 1..=5
      if i == 3:
          skip
  ```
- **`while` / `break` / `skip` / `return`:**
  ```fab
  while d * d <= n:
      if n % d == 0:
          return false
      d++
  ```

---

## 6. Structs, Enums, `Result`, and `when`
- **`struct` with defaults, constructors, and `with`:**
  ```fab
  struct Point
      x: int
      y: int = 0

  p1: Point = Point(3)
  p2: Point = p1 with (x: 10)
  ```
- **`enum` (unit & payload variants):**
  ```fab
  enum ParseError
      EmptyInput
      NegativePoints(value: int)
  ```
- **`Result[int]` & `when`:**
  ```fab
  when r
      ok(v) -> return v
      err(_) -> return 1
  ```

---

## 7. Lists & `|` Pipelines
- **List literals:** `nums: [int] = [1, 2, 3, 4]` (`nums.len`, `nums.data[i]`)
- **Range & list pipelines (`keep where`, `map`, `sum`, `count`):**
  ```fab
  0..n | keep where it % 2 == 0 | sum

  nums
  | keep where is_even(it)
  | map(it * 2)
  | sum
  ```

---

## 8. Modules, `defer`, `comptime`, & Inline Tests
- **Modules (`pub` & `use`):**
  ```fab
  use math_mod.ops (add_one as inc)
  ```
- **Scope-exit cleanup (`defer`):**
  ```fab
  defer free(buf)
  ```
- **Compile-time evaluation (`comptime`):**
  ```fab
  x := comptime 20 + 22
  ```
- **Forth-style stacks (`stack[int]`):**
  ```fab
  s: stack[int] = stack()
  s.push(10)
  s.push(20)
  s.swap()
  s.dup()
  ```
- **Inline `test` & `assert`:**
  ```fab
  test "is_even works"
      assert is_even(4)
      assert not is_even(3)
  ```

---

## 9. Complete Runnable Example

```fab
extern malloc(sz: u64) -> *u8
extern free(p: *u8)

is_even(x: int) -> bool = x % 2 == 0

even_sum(n: int = 10) -> int =
    0..n
    | keep where is_even(it)
    | sum

main():
    base := comptime 20 + 22
    buf := malloc(64)
    defer free(buf)

    s: stack[int] = stack()
    s.push(base)
    s.push(even_sum())
    s.swap()
    s.dup()

    printf("stack len=%lld top=%lld next=%lld\n", s.len, s.data[2], s.data[1])
    return 0
```
