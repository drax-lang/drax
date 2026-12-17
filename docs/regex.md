# Regex

Drax provides a small `Regex` module for regular expression matching on strings.

Patterns and input are treated as **bytes** (Drax strings are byte strings today), not Unicode code points.

Invalid patterns return an `Error` value (they do not end the program). "No match" is not an error: `test` returns `false`, `match` returns `nil`, and `find_all` returns an empty list.

## API

```drax
Regex.test(pattern, text) -> boolean | Error
Regex.match(pattern, text) -> [full, g1, g2, ...] | nil | Error
Regex.find_all(pattern, text) -> [str, ...] | Error
Regex.replace(pattern, text, replacement) -> string | Error
Regex.split(pattern, text) -> [str, ...] | Error
```

- `pattern` comes first, `text` second.
- `match` returns the full match at index `0` and capture groups at `1..n`. A group that did not participate in the match is `nil`.
- `replace` replaces all non-overlapping matches (left-to-right). In `replacement`, `$1`..`$9` insert capture groups and `$$` inserts a literal `$`.
- `split` splits `text` by matches of `pattern`.

## Supported syntax (v1)

- Literals
- `.` any character except newline
- Character classes: `[abc]`, `[a-z]`, `[^abc]`
- Escapes: `\d` `\D` `\w` `\W` `\s` `\S`, and escaped literals like `\.` `\(` `\\`
- Anchors: `^` `$`
- Groups: `(...)` (capturing)
- Alternation: `|`
- Quantifiers (greedy): `*` `+` `?` `{n}` `{n,}` `{n,m}`

Not supported in v1: lookahead/lookbehind, backreferences, named groups, lazy quantifiers.

## Errors

Invalid patterns return an `Error` value whose payload is a frame:

```drax
e = Regex.test("(", "x")
Error.is(e)                 # true
Error.message(e)            # "unclosed group"
Error.payload(e).pos        # 0
```

Common errors include `unclosed group`, `unclosed character class`, `bad quantifier`, `bad character range`, and `unexpected character`.

## Safety / performance

The engine is linear-time (Thompson/Pike NFA-style VM), so pathological patterns like `(a+)+$` do not cause catastrophic backtracking and return quickly.

Patterns and input are size-limited.

## Examples

```drax
Regex.test("^[a-z]+$", "drax")                 # true
Regex.match("(\\d+)-(\\d+)", "tel 12-34 x")    # ["12-34", "12", "34"]
Regex.find_all("\\d+", "a1 b22 c333")           # ["1", "22", "333"]
Regex.replace("\\s+", "a   b  c", " ")          # "a b c"
Regex.split("\\s*,\\s*", "a , b,c")             # ["a", "b", "c"]
Regex.test("(", "x")                            # Error({msg: "unclosed group", pos: 0})
```

Note on argument order: the pattern comes first. Because Drax pipe (`|>`) passes the left value as the first argument, piping text into Regex is not the natural form; use a small wrapper if you want pipe style.
