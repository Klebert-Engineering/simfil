# Simple Map Filter Language

The “Simple Map Filter Language” – short “simfil” – is a query language for
structured data.

## Language Basics

<!-- mcp:
title: "Simfil syntax and case"
keywords: ["syntax", "case sensitive", "identifier", "expression"]
-->
### Syntax

<!-- --8<-- [start:basics] -->

The syntax of simfil is case-insensitive in all cases but for symbols. This means that `any(...)`, `ANY(...)` and `Any(...)` all compile
to the same function.

<!-- mcp:
keywords: [field paths, nested objects, recursive traversal, wildcard]
-->
### Paths

To traverse objects and evaluate nested nodes, simfil provides the
path operators `.`, `*` and `**`, the latter two acting as a wildcards (direct child or recursive).

The expression `a.b` evaluates the left side (`a`) and, if it matches the current
node, the right one (`b`), resulting in the value of node “b” of node “a”.

A wildcard expression `a.**.b` does the same but `b` must not be a direct sub-node
of `a` but can occur anywhere bellow `a`. Note that this can match multiple nodes!
The result of wildcard expressions depends on the current execution mode they are
executed under (see [Modes][simfil-modes]).

The path `_` (underscore) represents the current node.
The path `*` (asterisk) represents any direct child node.
The path `**` (double asterisk) represents any child (recursive) plus the current element.

If you need to access field names dynamically, you can use the subscript operator `[<expression>]`.
Example: `*.["field name with spaces"]`.

<!-- mcp:
title: "Simfil fields and symbols"
keywords: ["quoted string", "field name", "enum symbol", "identifier"]
-->
### Symbols

Simfil parses unquoted identifiers as field names. String values should be
written as quoted literals, for example `field = "ABC"`.

When schema metadata is available, the compiler may reinterpret an unquoted
standalone token as a schema symbol. This is a schema rewrite, not a parser
rule: without schema metadata, `ABC` is the field `ABC`.

<!-- mcp:
keywords: [schema, enums, completion, bitmask, unknown fields]
-->
### Schema-Aware Field and Enum Resolution

When the caller supplies a schema for the current model, simfil can use that schema while compiling, completing, and evaluating path expressions. This keeps short queries practical without changing the core path syntax.

Schema-aware behavior is conservative:

- A standalone scalar field name can resolve to the concrete schema path that owns that field.
- A recursive wildcard such as `**.speedLimitKmh` can skip schema branches that cannot contain `speedLimitKmh`, which avoids scanning arbitrary object branches when the schema is precise.
- An unquoted operand can resolve to a string constant when the schema proves it belongs to an enum type.
- A standalone enum-like string literal can resolve to an equality comparison against the schema path that owns that enum value.
- If the same token can mean both a field and an enum-like value, field access wins. This keeps schema shorthand aligned with normal unquoted identifiers.

Examples:

```simfil
speedLimitKmh > 80
```

can be compiled against a schema as the concrete path that owns `speedLimitKmh`, while:

```simfil
SPEED_LIMIT_END
```

can be compiled as a comparison against schema paths whose enum type contains `SPEED_LIMIT_END`.

Other common schema-aware patterns:

```simfil
**.speedLimitKmh > 80
```

uses the recursive wildcard syntax while still allowing schema-guided pruning, and:

```simfil
"SPEED_LIMIT_END"
```

uses the quoted enum value inserted by schema-aware completion. Schema mode can
also resolve unquoted enum tokens when the schema proves they are enum values,
but quoted strings are the explicit representation.

Use explicit path syntax when you want to force field access:

```simfil
_.WARNING_SIGN
```

or:

```simfil
["WARNING_SIGN"]
```

<!-- mcp:
title: "Simfil subqueries"
keywords: ["subquery", "braces", "nested predicate", "current node"]
-->
### Sub-Queries

Sub-queries can be written as a brace-enclosed expression. Path modifications inside
a sub-query will not propagate to the outside. If the sub-query evaluates to a non-false result,
the value of its left side expression will be returned.

A basic sub-query could look like the following:
```
a.b{c}
```

Or (with the optional path separator):
```
a.b.{c}
```

Further path elements can follow:
```
a.b{c}.d
  ^
  Here, b is returned if c is non-false; null otherwise.
```

In the latter case, the value of `d` will only be returned if the sub-expression returned a non-false
value.

Note that the current node in and after the sub-query is the same (`b` in the examples given).

<!-- mcp:
keywords: [array, collection, cardinality, length, indexing]
-->
### Arrays

To check the existence of the string `"hello"` inside an array `b` you could write (note: `*` returns every direct child):
```
a.b.*{_ == "hello"}
```

Specific array elements can be accessed using the subscript `[<expression>]` operator.
<!-- --8<-- [end:basics] -->

## Modes

### Any

`any` returns a boolean indicating whether at least one evaluated value is truthy.
It does not return the first matching string or object. To select a value, use
`select(values, 0)`; use `or` for a truthy fallback.
```
any(a.**.b{c})
```

Will return `true` if the query evaluates to non-false for at least one node.

### Each / All

The mode `each` requires each node to match its query to return `true`.
```
each(a.**.b{c})
```

Will return `true` if each found `b{c}` evaluates to a non-false value.
Considering the following document, the function will return `true`.

```js
{
  a {
    b {
      c = true ← OK: a.b.c = true
    },
    x {
      b {
        c = true ← OK: a.x.b.c = true
      }
    }
  },
  ...
}
```

`all` is an alias for `each`.

<!-- mcp:
keywords: [count, cardinality, number of matches]
hint: Counting non-false expression results differs from measuring one array with the length operator.
-->
### Count

Count can be used to count matching nodes. The function evaluates to the number
of non-false evaluations of its query.

```
count(a.b.**.c) ← Counts all non-false c bellow "a.b"
```

To count the items of a list you can use the following code:
```
count(mylist.*)
```

<!-- mcp:
title: "Simfil value types"
keywords: ["null", "missing value", "undefined", "boolean", "integer", "string"]
-->
## Types

Simfil supports the following scalar types: `null`, `bool`, `int`, `float` (double precision), `string`, `bytes`, `bitmask` and `re`.
Additionally, the `model` type represents compound object/array container nodes.
All values but `null` and `false` are considered `true`, implicit boolean conversion takes place for operators
`and` and `or` only.

SIMFIL truthiness differs from JavaScript: only `null` and `false` are `false`; numeric zero
and empty strings are true. The postfix ? operator converts to boolean. Thus `not speed?`
distinguishes missing/`null` numeric speed from an explicit numeric zero, while `not flag?`
also matches an explicit `false` flag. Use an explicit `null` comparison when `false` must
count as present data. Direct missing-field access returns `null`.

A model can expose several readings under one virtual field. If `row.reading`
yields `0.02`, `0`, `0.02`, then `row.reading == 0` yields `false`, `true`,
`false` in that order. A string subscript such as `row[key]` (with `key` equal
to `"reading"`) and a wildcard lookup such as `**.reading` see the same readings.
Ordinary array-valued fields still return **one array**; use `row.values.*` to
select its elements.

Functions can return values of types other than the ones mentioned. See [Functions][simfil-functions] for details.

### Named Values And Bitmasks

With schema mode enabled, `speed = SPEED_UNLIMITED` compares against the named
value in that particular speed type. The same name may mean different raw
numbers in different types. Quoted `'SPEED_UNLIMITED'` stays a string, and an
unknown numeric code stays numeric. Standalone numeric symbols search declared
positions; standalone flag symbols search for membership, not exact equality.

`hasFlag(flags, 'TRUCK')` checks all bits of the declared flag. Composite flags,
overlaps, aliases and unknown active bits are supported. A named zero flag matches
exactly zero; an unknown flag name is an error. `flags = 3` tests exact bits,
whereas `flags & 3` returns another bitmask. Zero masks, like integer zero, are
truthy: do not use bitwise-result truthiness as a membership test.

Use `bitmask(flags, '0x8000000000000000')` to construct full-width bits in an
existing mask's type. Decimal strings also work. Bitwise `&`, `|`, `^`, `~`,
`<<`, and `>>` preserve the mask type; complement and shifts honor its declared
width. Mixing incompatible types, negative integers or floats is rejected.
Arithmetic and numeric casts are not implicit mask conversions.

<!-- mcp:
title: "Simfil type conversion"
keywords: ["cast", "integer", "float", "number", "string", "conversion"]
-->
## Type Casting

Types values can be cast/interpreted to a different type using the `as` operator.
The following types can be target types for a cast:
* `bool` - See operator [`?`](#Operators) and [Types](#Types).
* `int` - Converts the value to an integer. Returns 0 on failure.
* `float` - Converts the value to a float. Returns 0 on failure.
* `string` - Converts the value to a string. Boolean values are converted to either "true" or "false".
* `bytes` - Converts the value to bytes.

Byte literals are written using the `b` prefix, e.g. `b"hello"` or `b'hello'`.
Escape sequences `\n`, `\r`, `\t`, `\\`, `\"`, and `\'` are supported.
Bytes can also be written explicitly using `\xNN` (hex), e.g. `b"\x41\x00"`.

<!-- mcp:
keywords: [operators, comparisons, length, arithmetic, boolean]
-->
## Operators

<!-- --8<-- [start:operators] -->

| Operator            | Function                                                                                                |
|---------------------|---------------------------------------------------------------------------------------------------------|
| `[ a ]`             | Array/Object subscript, index expression can be of type `int` or `string`.                              |
| `{ a }`             | Sub-Query (inside sub-query `_`  represents the value the query is applied to).                         |
| `. b` or `a . b`    | Direct field access; yields the value(s) of field `b`, or `null` if missing.                             |
| `a as b`            | Cast a to type b (one of `bool`, `int`, `float`, `string` or `bytes`).                                  |
| `a ?`               | Get boolean value of `a` (see ##Types).                                                                 |
| `a ...`             | Unpacks `a` to a list of values (see function `range` under [Functions][simfil-functions] for example)        |
| `typeof a`          | Returns the type of the value of its expression (`"null"`, `"bool"`, `"int"`, `"float"`, `"string"` or `"bytes"`). |
| `not a`             | Boolean not.                                                                                            |
| `# a`               | Returns the length of a string, bytes, or array value.                                                  |
| `~ a`               | Bitwise not.                                                                                            |
| `- a`               | Unary minus.                                                                                            |
| `a * b`             | Multiplication.                                                                                         |
| `a / b`             | Division.                                                                                               |
| `a % b`             | Modulo.                                                                                                 |
| `a + b`             | Addition or string concatenation.                                                                       |
| `a - b`             | Subtraction.                                                                                            |
| `a << b` / `a >> b` | Bitwise left shift / bitwise right shift                                                                |
| `a & b`             | Bitwise and.                                                                                            |
| `a \| b`            | Bitwise or.                                                                                             |
| `a ^ b`             | Bitwise XOR.                                                                                            |
| `a < b` / `a <= b`  | Less than / less than or equal to.                                                                      |
| `a > b` / `a >= b`  | Greater than / greater than or equal to.                                                                |
| `a == b` / `a != b` | Equal to / not equal to. `a = b` is an alias for `a == b`.                                              |
| `a or b`            | Logical or, returning the first non-false argument (like JavaScript).                                   |
| `a and b`           | Logical and, returning the first false argument (like JavaScript).                                      |

*Note:* When comparing values of incompatible types (e.g. `1 == "a"` or `"text" > 1`), the result is always `false`.
The `!=` operator will always return `true` in such cases.

### Precedence

| Operators                              | Precedence |
|----------------------------------------|------------|
| `.`                                    | 12         |
| `{}`                                   | 11         |
| `[]`                                   | 10         |
| `?`, `...`                             | 9          |
| `typeof`, `not`, `#`, `~`, `-` (unary) | 8          |
| `as`                                   | 7          |
| `*`, `/`, `%`                          | 6          |
| `+`, `-`                               | 5          |
| `<<`, `>>`, `&`, `\|`, `^`             | 4          |
| `<`, `<=`, `>`, `>=`                   | 3          |
| `==`/`=`, `!=`,                        | 2          |
| `and`, `or`                            | 1          |

<!-- --8<-- [end:operators] -->

## Explicit schema-symbol membership

`hasSymbol(value, 'ANIMALS')` tests whether the value or its descendants contain a matching enum or named value declared by their schemas. Equal untyped strings or numbers do not count as declared symbols. The result is one boolean and remains the same when composed with `any(...)`, `and`, or `or`.

Prepared searches may use `hasSymbol(value, name, schemaIdentity, typeId)` to select one exact declaring type. The type ID belongs to that immutable schema artifact. An identically named symbol from another type or artifact does not match. This qualified form lets a search client resolve ambiguity before dispatch without expanding recursive schemas into incomplete lists of paths.

## Functions

<!-- --8<-- [start:functions] -->

<!-- mcp:
keywords: [trace, diagnostics, debug expression]
-->
#### `trace(expr, limit=<...>, name=<...>)`

Counts and measures all calls to its expression under the identifier `name` or the string
representation of `expr` if no name is given. Returns the value of `expr`. The result values
of `expr` are stored for debugging purposes; see `limit`.

*Example*
```
trace(a.**.b{trace("sub", c == "test")})
trace(**.speedLimitKmh, name="speed limits")
```

Arguments:
- `expr` The expression to trace
- `limit` The maximum number of values of `expr` to store with the trace entry
- `name` A human-readable name of the trace entry; defaults to the string representation of `expr`.

#### `range(begin, end)`

The function returns a value of type `irange`, which overloads the following operators:
- `==` Tests if an element is inside the range
- `!=` Tests if an element is outside the range
- `...` Unpacks the range to its values (e.G. `range(1,5)... => {1, 2, 3, 4, 5}`)
- `string` Converts the range to a string representation (`'begin..end'`)

*Example*
```
range(1, 5) => 1..5

typeof range(1, 5) => 'irange'  # Get type of a range object
range(1, 5) as string => '1..5' # Convert range to string
range(1, 100)... % 2 == 0 => 50 # Get all even numbers in range 1..100
```

#### `arr(...)`

Returns its arguments.
```
arr(1, 2, 3) => {1, 2, 3}
```

*Example*
```
v == arr(1, 5, 11) ← Results in three comparisons, one against each element
```

#### `split(str, sep, keep_empty=true)`

Splits a string into sub-strings
```
split('hello world', ' ')
```

*Example*
```
split('hello world', ' ') => 'hello', 'world'
```

#### `select(values..., index, count=1)`

Selects a slice of values
```
select(arr('a', 'b', 'c'), 1)
```

Index is zero based!
If `count` is <= 0, all trailing values are returned.

*Example*
```
select(arr('a', 'b', 'c'), 1) => 'b'
select(arr('a', 'b', 'c'), 1, 2) => 'b', 'c'
select(arr('a', 'b', 'c'), 0, 0) => 'a', 'b', 'c'
```

<!-- mcp:
title: "Simfil sum and reduction"
keywords: ["sum", "aggregate", "total", "reduce", "accumulator"]
-->
#### `sum(values..., expr=$sum + $val, init=0)`

Returns the sum of all values `values`. Uses the expression `expr` if given.
Initial value of `$sum` is set to `init`. The result value of `expr` is stored
into `$sum`, which then gets returned by the function. The zero based index of the current
element is accessible as `$idx`.

Note: `$sum`, `$val` and `$idx` are pseudo-fields injected into the current context.

*Example*
```
sum(range(1, 10)...) => 55
sum(range(1, 10)..., $sum * $val, 1) => 3628800

-- Joining a list of strings with ', '
sum(list, #$sum > 0 and $sum + ', ' + $val or $val, '')
```

#### `min(values...)`

Returns the smallest non-null value produced by its arguments. Missing and null
values are ignored, and arguments may produce several values. If no argument
produces a value, the result is null. Values are compared with the ordinary `<`
operator and should therefore be mutually comparable.

A final literal participates in the comparison like every other value. It can
therefore provide both a fallback for missing paths and an upper bound.

*Example*
```
min(8, 3, 5) => 3
min(optional.rank, 7) => 7  # when optional.rank is absent
```

#### `max(values...)`

Returns the largest non-null value produced by its arguments. Missing and null
values are ignored, and arguments may produce several values. If no argument
produces a value, the result is null. Values are compared with the ordinary `>`
operator and should therefore be mutually comparable.

A final literal can provide both a fallback for missing paths and a lower
bound.

*Example*
```
max(8, 3, 5) => 8
max(optional.rank, 0) => 0  # when optional.rank is absent
```

<!-- mcp:
title: "Simfil object keys"
keywords: ["keys", "field names", "object properties"]
-->
#### `keys(object)`

Returns all sub-element keys of object `object`

*Example*
```
keys(a.b) => 'c', 'd', ...
```

<!-- mcp:
title: "Simfil regular expressions"
keywords: ["regex", "regular expression", "text matching", "string pattern"]
-->
#### `re(str)`

Compiles a regular expression string to an `re` object, which holds a compiled regular expression.
For regular expression literals you can also use a string literal prefixed by `re` as a short form: `re'prefix.*'`.

*Example*
```
-- Test if a.b matches the regular expression "prefix.*"
a.b = re("prefix.*")

-- Test if a.b does not match "prefix.*"
a.b != re("prefix.*")
```

<!-- --8<-- [end:functions] -->

[simfil-modes]: #modes
[simfil-functions]: #functions
