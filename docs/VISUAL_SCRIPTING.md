# Visual scripting

Script graphs are node graphs, like Unreal's Blueprints: events start chains of nodes connected by **execution links** (white: what runs,
in which order), and **data links** carry values between them. They are saved as `.igscript` files and need no compiler: the engine
type-checks a graph (`sg::compile`) and runs it in a small interpreter (`sg::Instance`, one per entity that uses the graph).

The code is `engine/script_graph/script_graph.h/.cpp` (namespace `ignis::sg`); tests are in `tests/test_script_graph.cpp`.

| Stage | What | State |
|---|---|---|
| 1 | Core: graph model, `.igscript` files, node library, compiler and interpreter, tests | done |
| 2 | Runtime: a `ScriptGraph` component, engine nodes (transforms, input, physics, spawning, materials, audio), `ignis_run` and editor Play, hot reload | planned |
| 3 | Editor: the Scripting workspace (node canvas, variables, compile errors on nodes, live debug highlighting) | planned |
| 4 | Functions and macros, more nodes, a sample project | planned |

## How a graph runs

- **Events** start chains: `Start` (once), `Update` (every frame, with `DeltaTime`) and `CustomEvent` (fired by name by a `CallEvent`
  node or by the host: `Instance::fire("Name", args)`). Each event may appear once in a graph.
- **Impure nodes** have exec pins and run when a chain reaches them; their data outputs keep the value from their last run.
- **Pure nodes** (math, comparisons, getters) have no exec pins. They are evaluated each time an input that uses them is read, so a
  `RandomFloat` read twice gives two numbers.
- **Flow**: `Branch`, `Sequence` (runs Then 0..3, each chain to its end), `ForLoop` (First..Last, both included), `WhileLoop`, `DoOnce`
  (with Reset), `FlipFlop`, `Gate` (Open, Close, Toggle) and `Delay`. A `Delay` ends the chain and continues from Completed after its
  duration; reaching it again while it waits does nothing. In a `Sequence`, the next output runs right after a chain stops at a Delay.
- **Variables** are declared on the graph with a type and a starting value; `GetVariable` and `SetVariable` name one. Every instance has
  its own copy.
- A fire, or a resumed Delay, may run at most 100,000 nodes (`Instance::kMaxSteps`); more stops the chain with a runtime error ("an
  endless loop?"). Custom events calling each other nest at most 32 deep.

## Types

`Bool`, `Int`, `Float`, `Vec3`, `Entity` and `String`. Ints, Floats and Bools convert to each other, numbers widen to a Vec3 (all three
components), and anything converts to a String. Math nodes have *Any* pins that take the widest type connected (Int < Float < Vec3), so
`Add` adds whole numbers, numbers or vectors, and `Int / Int` stays an Int. The compiler reports, on the node:

- inputs that cannot be converted, and Any inputs that do not agree (a Vec3 and a String);
- variables that do not exist, events in the graph twice, custom events without a name;
- node types the engine does not know (a graph from a newer engine, or one using a missing plugin's nodes);
- a loop through pure nodes (the editor refuses to make one; a hand-edited file can hold one).

A graph with errors does not run.

## Nodes

| Category | Nodes |
|---|---|
| Events | Start, Update, CustomEvent |
| Flow | Branch, Sequence, ForLoop, WhileLoop, DoOnce, FlipFlop, Gate, Delay, CallEvent, Print |
| Variables | GetVariable, SetVariable |
| Constants and context | Float, Integer, Boolean, Text, Self, Time |
| Math | Add, Subtract, Multiply, Divide, Modulo, Min, Max, Negate, Abs, Clamp, Lerp, Sin, Cos, Sqrt, Power, Floor, Round, RandomFloat, RandomInteger |
| Logic | Less, LessEqual, Greater, GreaterEqual, Equal, NotEqual, And, Or, Not, Select |
| Vector | MakeVec3, BreakVec3, Length, Normalize, Dot, Cross, Distance |
| Text | Append, ToText |

Random numbers come from the instance's seed, so a run can be repeated exactly.

### Adding nodes

A host (the engine in stage 2, a plugin later) adds node types with `sg::register_node` before compiling graphs that use them:

```cpp
sg::register_node({"Poke", "Game", "Pokes the host.",
                   {{"In", sg::Type::Exec, {}}, {"Times", sg::Type::Int, sg::Value::integer(1)}},
                   {{"Out", sg::Type::Exec, {}}}, {}, false,
                   [](sg::Ctx& c) {
                     static_cast<Game*>(c.host())->poke(int(c.in(1).to_int()));
                     return 0;   // follow exec output 0 ("Out")
                   }});
```

`Ctx::in` reads an input (following its link), `out` sets an output, `state` is per-instance storage, `push_resume` makes the node run
again when the chain it starts ends (loops), `delay` suspends, and `error` logs a runtime error.

## The file format

```json
{
  "format": "ignis-script-graph", "version": 1,
  "variables": [{"name": "Count", "type": "Int", "value": 3}],
  "nodes": [
    {"id": 1, "type": "Start", "x": 0, "y": 0},
    {"id": 2, "type": "Print", "x": 220, "y": 0, "inputs": {"Text": "Hello"}},
    {"id": 3, "type": "GetVariable", "x": 0, "y": 120, "props": {"Name": "Count"}}
  ],
  "links": [{"from": 1, "out": "Out", "to": 2, "in": "In"}]
}
```

Pins are named, so files survive pins being added to a node type. Unknown node types, pins and properties are dropped with a warning
when loading; links that are no longer valid are dropped too.
