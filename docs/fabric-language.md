# Fabric (`.fab`) Language Manual

Fabric is a minimal, C-ABI-compatible language built on CFabric's wire-based IR, optimizer, and multi-target backends. It drops the C preprocessor and `{ }` braces in favor of indentation, no-alias pointers/slices by default, and readable `|` pipelines.

---

## Quick Start

### CLI
```sh
./cfabric examples/fab/primes.fab
```

See [examples/fab](../examples/fab/) for runnable programs and the [syntax reference](fabric-syntax.md#6-structs-methods-enums-result-and-when) for struct methods and receiver-first calls.

### Embedded (`libcfabric`)
```c
#include "cfabric.h"

const char *src =
    "even_sum(n: i32) -> i32 =\n"
    "    0..n\n"
    "    | keep where it % 2 == 0\n"
    "    | sum\n";

if (cf_compile_fab(src) == 0) {
    int result = cf_fn(int, even_sum, int)(10); // 20
}
```

---

## Types

| Fabric Type | C-ABI Equivalent |
|---|---|
| `i8`, `i16`, `i32`, `i64` | `int8_t`, `int16_t`, `int32_t`, `int64_t` |
| `u8`, `u16`, `u32`, `u64` | `uint8_t`, `uint16_t`, `uint32_t`, `uint64_t` |
| `f32`, `f64` | `float`, `double` |
| `bool`, `void` | `bool`, `void` |
| `*T`, `[]T` | `T * restrict` (no-alias by default) |

---

## Functions & Variables

Expression-bodied functions use `=`:
```fab
add_mul(a: i32, b: i32, c: i32) -> i32 = a * b + c
```

Block-bodied functions use `:` and indentation, with `:=` for local variables:
```fab
main() -> i32:
    x := 10
    if x == 10:
        return 0
    return 1
```

External C-ABI functions use `extern`:
```fab
extern printf(fmt: *u8, ...) -> i32
```

---

## `|` Pipelines

Ranges (`start..end`) can be chained with `|` stages using `it` as the implicit element:

```fab
even_sum(n: i32) -> i32 =
    0..n
    | keep where it % 2 == 0
    | sum
```

- `0..n`: half-open integer range `[0, n)`.
- `keep where <cond>`: filters elements where `<cond>` is true.
- `sum`: reduces the remaining elements by addition.

---

## Complete Example

```fab
extern printf(fmt: *u8, ...) -> i32

even_sum(n: i32) -> i32 =
    0..n
    | keep where it % 2 == 0
    | sum

main() -> i32:
    s := even_sum(10)
    printf("even_sum(10) = %d\n", s)
    return 0
```

---

## Full Showcase Example (Task & Sprint Tracker with Methods & `print`)

```fab
struct Task
    title: str
    points: int
    done: bool = false
    assignee: str? = none

    is_open() -> bool = not self.done

    complete(by: str? = none) -> Task =
        self with (done: true, assignee: by ?? self.assignee)

    summary() -> str =
        owner = self.assignee ?? "unassigned"
        "{self.title} ({self.points} pts, owner: {owner})"

top_remaining(tasks: [Task]) -> Task? =
    tasks
    | keep where it.is_open()
    | max_by(it.points)

completed_for(tasks: [Task], person: str) -> int =
    tasks
    | keep where not it.is_open() and it.assignee == person
    | map(it.points)
    | sum

main() =
    tasks = [
        Task("Set up CI pipeline", 3, true, "Ada"),
        Task("Design auth flow", 8, false, "Linus"),
        Task("Write API docs", 5, false),
        Task("Fix login bug", 8, true, "Ada"),
        Task("Tune database index", 13, false, "Grace")
    ]

    updated = tasks | map(
        if it.title == "Write API docs"
            it.complete("Linus")
        else
            it
    )

    ada_pts = completed_for(updated, "Ada")
    linus_pts = completed_for(updated, "Linus")

    print("Ada done: {ada_pts} pts | Linus done: {linus_pts} pts")

    when top_remaining(updated)
        some(task) -> print("Next up: {task.summary()}")
        none     -> print("All tasks complete!")

    0
```

---

## Error Handling (`Result[T, E]`, `ok` / `err`, `?`, `??`, `when`)

- **`T?` (`some` / `none`)**: when "nothing found" is normal.
- **`Result[T, E]` (`ok` / `err`)**: when an operation can fail with a reason (`Result[T]` defaults `E` to `str`).
- **`?`**: unwraps `ok(val)` or returns `err(e)` early from the current function.
- **`??`**: falls back to a default value on `err` or `none`.
- **`when`**: branches explicitly on `ok(val)` / `err(e)` (or `some(val)` / `none`).

```fab
parse_points(raw: str) -> Result[int, str] =
    when raw.to_int()
        some(n) ->
            if n < 0
                err("points cannot be negative")
            else
                ok(n)
        none -> err("invalid number: '{raw}'")

parse_line(line: str) -> Result[Task, str] =
    parts = line.split(",")
    if parts.len != 2
        err("expected 'title,points' but got '{line}'")
    else
        pts = parse_points(parts[1].trim)?
        ok(Task(parts[0].trim, pts))
```

---

## EBNF Grammar

```ebnf
program       = { top_item } ;
top_item      = extern_decl | struct_decl | fn_decl ;

extern_decl   = "extern" , ident , "(" , [ param_list ] , ")" , [ "->" , type_expr ] ;
struct_decl   = "struct" , ident , indent_block( { field_decl | method_decl } ) ;
field_decl    = ident , ":" , type_expr , [ "=" , expr ] ;
method_decl   = ident , "(" , [ param_list ] , ")" , [ "->" , type_expr ] , "=" , body ;
fn_decl       = ident , "(" , [ param_list ] , ")" , [ "->" , type_expr ] , "=" , body ;

param_list    = param , { "," , param } , [ "," , "..." ] ;
param         = ident , [ ":" , type_expr ] , [ "=" , expr ] ;

type_expr     = base_type , [ "?" ] ;
base_type     = "[" , type_expr , "]"
              | "Result" , "[" , type_expr , [ "," , type_expr ] , "]"
              | ident ;

body          = expr | indent_block( { stmt_or_expr } ) ;
stmt_or_expr  = binding | expr ;
binding       = ident , "=" , expr ;

expr          = pipe_expr ;
pipe_expr     = fallback_expr , { "|" , pipe_stage } ;
pipe_stage    = "keep" , "where" , expr
              | "map" , "(" , expr , ")"
              | ident , [ "(" , [ arg_list ] , ")" ] ;

fallback_expr = postfix_expr , [ "??" , fallback_expr ] ;
postfix_expr  = primary , { "." , ident , [ "(" , [ arg_list ] , ")" ]
                        | "[" , expr , "]"
                        | "?"
                        | "with" , "(" , named_arg_list , ")" } ;

primary       = literal | ident | if_expr | when_expr | list_lit | "(" , expr , ")" ;
if_expr       = "if" , expr , ( "then" , expr , "else" , expr | indent_block( expr ) , "else" , indent_block( expr ) ) ;
when_expr     = "when" , expr , indent_block( { when_arm } ) ;
when_arm      = pattern , [ "if" , expr ] , "->" , body ;
pattern       = "some" , "(" , ident , ")" | "none" | "ok" , "(" , ident , ")" | "err" , "(" , ident , ")" | ident ;

list_lit      = "[" , [ arg_list ] , "]" ;
arg_list      = arg , { "," , arg } ;
named_arg_list= named_arg , { "," , named_arg } ;
arg           = [ ident , ":" ] , expr ;
named_arg     = ident , ":" , expr ;
```

---

## Modules, Visibility (`pub`), and Imports (`use`)

- **File-to-module mapping:** `src/task/model.fab` maps to `task.model` with zero boilerplate.
- **Visibility (`pub`):** Top-level items and struct members are private by default; mark exports with `pub`.
- **Imports (`use`):**
  - Qualified: `use task.model` -> `task.model.Task(...)`
  - Selective: `use task.model (Task)` -> `Task(...)`
  - Aliased: `use task.parser (parse_line as parse_task)`

```ebnf
top_item      = use_decl | [ "pub" ] , ( extern_decl | struct_decl | fn_decl | pub_binding ) ;
use_decl      = "use" , module_path , [ "(" , import_list , ")" ] ;
module_path   = ident , { "." , ident } ;
import_list   = import_item , { "," , import_item } ;
import_item   = ident , [ "as" , ident ] ;
```

---

## Destructuring & Pattern Matching

- **Bindings:** `[a, b, ...rest] = list`, `[_, second] = list`, `Point(px, py) = p`, `Point(x: xv, ..) = p`.
- **`for` loops:** `for Pair(name, score) in pairs` or `for [k, v], idx in rows.indexed()`.
- **`when` arms:** nested patterns with literals and `_` wildcards (`ok(Task(title, pts, true, _))`, `err("timeout")`, `[]`, `[a, b, ..._]`).

```ebnf
binding       = pattern , "=" , expr ;
for_loop      = "for" , pattern , [ "," , ident ] , "in" , range_or_expr , indent_block( { stmt_or_expr } ) ;

pattern       = literal
              | "_"
              | "..." , [ ident ]
              | ident , "(" , [ pattern_list ] , ")"
              | "[" , [ pattern_list ] , "]"
              | ident ;

pattern_list  = pattern , { "," , pattern } , [ "," , ".." ] ;
```

---

## Enums (Unit & Payload Variants)

```fab
enum ParseError
    EmptyInput
    BadFormat(raw: str)
    InvalidNumber(raw: str)
    NegativePoints(value: int)
```

```ebnf
top_item      = use_decl | [ "pub" ] , ( extern_decl | struct_decl | enum_decl | fn_decl | pub_binding ) ;
enum_decl     = "enum" , ident , indent_block( { variant_decl | method_decl } ) ;
variant_decl  = ident , [ "(" , [ field_list ] , ")" ] ;
field_list    = field_decl , { "," , field_decl } ;
```

---

## Cross-Layer Error Conversion (`from`, `.map_err`)

- **`from(err: SubErr) -> SuperErr` on an enum:** lets `?` convert `Result[T, SubErr]` into `Result[T, SuperErr]` automatically.
- **`.map_err(...)`:** converts errors explicitly at the call site when adding local context or using a helper function.

```fab
pub enum AppError
    TaskNotFound(id: int)
    StorageUnavailable
    InvalidTask(reason: str)

    from(err: DbError) -> AppError =
        when err
            NotFound(_, id)  -> TaskNotFound(id)
            Disconnected     -> StorageUnavailable
            QueryFailed(msg) -> StorageUnavailable
```

---

## Inline `test` Blocks & `assert`

```fab
test "even_sum sums even numbers below n"
    assert even_sum(10) == 20
    assert even_sum(0) == 0
```

```ebnf
top_item      = use_decl | test_decl | [ "pub" ] , ( extern_decl | struct_decl | enum_decl | fn_decl | pub_binding ) ;
test_decl     = "test" , string_lit , indent_block( { stmt_or_expr } ) ;
assert_stmt   = "assert" , expr , [ "," , expr ] ;
```

### Table-Driven Tests (`cases ... do`)

```fab
test "add_mul across inputs"
    cases
        a  | b  | c  | want
        3  | 4  | 5  | 17
        0  | 10 | 2  | 2
        -2 | 3  | 10 | 4
    do
        assert add_mul(a, b, c) == want
```

```ebnf
test_stmt     = table_test | assert_stmt | stmt_or_expr ;
table_test    = "cases" , indent_block( header_row , { data_row } ) , "do" , indent_block( { test_stmt } ) ;
header_row    = ident , { "|" , ident } ;
data_row      = expr , { "|" , expr } ;
```

---

## Closures & Lambdas (`params -> body`)

- **Single untyped param:** `x -> x * 2`
- **Multiple / zero / typed params:** `(a, b) -> a + b`, `() -> counter + 1`, `(x: int) -> x * 2`
- **Function types:** `(int, str) -> bool`, `() -> Result[str, AppError]`

```ebnf
type_expr        = fn_type | base_type , [ "?" ] ;
fn_type          = "(" , [ type_list ] , ")" , "->" , type_expr ;
type_list        = type_expr , { "," , type_expr } ;

primary          = lambda_expr | literal | ident | if_expr | when_expr | list_lit | "(" , expr , ")" ;
lambda_expr      = lambda_params , "->" , body ;
lambda_params    = ident | "(" , [ typed_param_list ] , ")" ;
typed_param_list = typed_param , { "," , typed_param } ;
typed_param      = ident , [ ":" , type_expr ] ;
```
