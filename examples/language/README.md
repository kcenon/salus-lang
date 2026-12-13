# Salus Language Walkthrough

> **Language**: **English** | [한국어](README.ko.md)

Build the prototype from the repository root. A C++20 compiler and GNU Make are required, and `clang++` is required for the native example.

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
```

## Packing Plan by Order

`plan` takes three orders as a fixed-length array `[i32; 3]`. It iterates over each order with `for order in orders` and updates the box and loose-item counters declared with `var`. Integer division computes how many full boxes each order fills. The result is returned in named struct fields, and an `if` expression determines the processing status. [Packing plan source](packing_plan.sal)

```sh
"$salus" run examples/language/packing_plan.sal
```

```text
box 1
box 2
box 3
manual: 6 loose
```

Each box holds 4 items. Order quantities of 10, 6, and 2 fill 2, 1, and 0 boxes respectively. Summing the 2 loose items from each order leaves 6 items for manual sorting. Changing the orders to `[4, 8, 0]` keeps the box numbers the same while changing the final line to `ready: 0 loose`. Removing `=` from `1..=count` omits the label for box 3.

## Cold Storage Temperature Log

`f64[Cel]` represents a temperature point on the Celsius scale, while `f64[K]` represents a temperature difference here. Adding a difference to a temperature point produces the final temperature, and subtracting two temperature points yields the temperature rise. `as f64[[degF]]` explicitly converts the final temperature point to Fahrenheit. [Cold storage source](cold_storage.sal)

```sh
"$salus" run examples/language/cold_storage.sal
```

```text
end 7 Cel (44.6 [degF])
change 3 K
review true
```

Both the review threshold and the temperature rise are 3 K, so the output is `review true`. Raising the threshold in the last call to `4[K]` produces `review false`, and changing it to `-1[K]` triggers `E_RUNTIME` in the `pre` contract. Changing `start + 3[K]` to `start + 3[Cel]` causes `check` to reject adding two temperature points with `E_UNIT`.

## Inspection Log Classification

Values read from standard input are classified into `Entry::Line` and `Entry::End`. `while let` loops while lines remain, and `if let` skips blank lines or breaks out of the loop on `END`. `let … else` selects only `SCAN` records, and `match` classifies the response codes. The first `BUSY` hits the guarded arm and returns `retry`; subsequent ones fall through to the next arm and return `hold`. [Inspection log source](inspection_log.sal)

```sh
printf 'SCAN|PASS\n\nSCAN|BUSY\nSCAN|BUSY\nNOTE|OK\nSCAN|NEW\nEND\nSCAN|OK\n' |
  "$salus" run examples/language/inspection_log.sal
```

```text
accepted
retry
hold
ignored
review
done
```

`PASS` and `OK` are handled by the same arm. `NOTE|OK` is classified as `ignored`, and the unseen `SCAN|NEW` is classified as `review`. `SCAN|OK` after `END` is not read.

## Checking Results Across Execution Engines

`run --engine mir` produces the same output. The commands below build a native executable for the packing plan in a temporary directory. The final command cross-verifies all 6 tests across the three examples on the AST, MIR, and native engines.

```sh
"$salus" run --engine mir examples/language/packing_plan.sal
work=$(mktemp -d)
"$salus" build -o "$work/packing_plan" examples/language/packing_plan.sal
"$work/packing_plan"
"$salus" test --engines=both examples/language
```

Standalone runnable examples for function contracts, modules, ownership, and concurrency can be found in [Prototype Usage](../../docs/usage.md). Syntax added after this walkthrough—such as tuples, optional values (`T?`), range types, code systems, closures, and pipes—is covered with examples in the [User Guide](../../docs/guide/README.md).
