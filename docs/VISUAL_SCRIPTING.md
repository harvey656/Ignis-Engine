# Visual scripting

Script graphs are node graphs, like Unreal's Blueprints: events start chains of nodes connected by **execution links** (white: what runs,
in which order), and **data links** carry values between them. They are saved as `.igscript` files and need no compiler: the engine
type-checks a graph (`sg::compile`) and runs it in a small interpreter (`sg::Instance`, one per entity that uses the graph).

The code is `engine/script_graph/script_graph.h/.cpp` (namespace `ignis::sg`); tests are in `tests/test_script_graph.cpp`.

| Stage | What | State |
|---|---|---|
| 1 | Core: graph model, `.igscript` files, node library, compiler and interpreter, tests | done |
| 2 | Runtime: the `ScriptGraph` component, engine nodes, `ignis_run` and editor Play, hot reload | done |
| 3 | Editor: the Scripting workspace (node canvas, variables, errors on nodes, live debugging) | done |
| 4 | Functions, more nodes, the Graph Playground sample project | done |

## Running graphs on entities

Give an entity a **ScriptGraph** component (Add Component in the editor, or `"ScriptGraph": {"file": "scripts/door.igscript"}` in a scene
file). Its fields:

| Field | |
|---|---|
| `file` | the `.igscript`, relative to the project folder (`ignis_run` with a loose scene: the scene's folder) |
| `enabled` | 0 stops the graph; 1 (re)starts it |
| `seed` | random numbers (0: derived from the entity) |
| `status` | written by the runtime: 0 not started, 1 running, 2 the file is missing or has errors (see the log) |

The script runtime (`ScriptRuntime`, used by `ignis_run` and the editor's Play) runs every ScriptGraph after the script plugin's update,
with or without a plugin: one instance per entity, `Start` on its first frame, then `Update` every frame. Each entity's graph has its own
variables. Graph files are compiled once and shared by every entity that uses them.

**Hot reload**: save a graph while the game runs and, within half a second, every entity using it restarts with the new version
(`Start` runs again). A version with errors is reported in the log and the last good version keeps running. The code is
`engine/script/graph_system.h/.cpp` (`GraphSystem`, `ScriptRuntime::graphs()`).

## The editor

![The Script Graph panel during Play: the nodes that just ran are outlined, the variable shows its live value](images/script-graph.png)

The **Scripting** workspace holds the **Script Graph** panel, next to the Hierarchy and the Inspector.

- **Files**: + makes a new graph in `scripts/` next to the project (with Start and Update), the folder button opens a `.igscript`, the combo
  switches between open graphs (`*` = unsaved). Save writes the file; Save Project and Play save every edited graph first.
- **Use on selection** gives the selected entities a ScriptGraph component that runs the graph (undoable; the path is stored relative to
  the project).
- **Canvas**: right-click for the node menu (searchable; Variables lists a getter and setter per variable), drag from a pin to link
  (exec to exec, values of types that convert), drag a linked value input to move its link, Alt+click a pin to break its links. Middle or
  right drag pans, the wheel zooms, F frames the graph, Delete and Ctrl+D delete and duplicate. Undo / Redo act on the graph while it has focus.
- **Details**: the graph's variables (name, type, default; renaming updates its getters and setters), the selected node's settings and
  unlinked input values, and the problems: every compile error is on its node (red) and in the list (click to go to the node).
- **Debugging**: while the simulation plays, pick an entity running the graph (the selected one by default). Nodes that ran in the
  last quarter second are outlined and the exec links between them light up; the variables show their live values, hovering a node says
  when it last ran, and runtime errors (a runaway loop, a division by zero) are listed. Saving an edited graph during Play reloads it in
  the running game.

`ignis_editor --headless-ui OUT.png --select Sphere --script-graph-demo good|broken [--simulate N]` builds a graph through the same edits,
saves it, assigns it and reports; CTest runs it (`editor_script_graph_*`).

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
| Math | Add, Subtract, Multiply, Divide, Modulo, Min, Max, Negate, Abs, Sign, Clamp, Lerp, MapRange, Sin, Cos, Tan, Atan2, Sqrt, Power, Floor, Ceil, Round, RandomFloat, RandomInteger, RandomBool |
| Logic | Less, LessEqual, Greater, GreaterEqual, Equal, NotEqual, And, Or, Not, Select |
| Vector | MakeVec3, BreakVec3, Length, Normalize, Dot, Cross, Distance |
| Text | Append, ToText |
| Functions | FunctionEntry, FunctionReturn, CallFunction (see [Functions](#functions)) |

Random numbers come from the instance's seed, so a run can be repeated exactly.

### Engine nodes

Entity inputs left unconnected mean the graph's own entity ("self"). Positions, rotations and scales are the entity's Transform (world
space for entities without a parent); rotations are in degrees (X pitch, Y yaw, Z roll); an entity faces its -Z axis.

| Category | Nodes |
|---|---|
| Events | TriggerEnter, TriggerExit (Other: what entered or left this entity's trigger collider) |
| Transform | GetPosition, SetPosition, Translate (world or local axes), GetRotation, SetRotation, Rotate, LookAt, GetScale, SetScale, GetForward, GetRight, GetUp |
| Entity | FindEntity (by name), GetName, IsValid, DestroyEntity, SpawnPrefab, SpawnShape and AddShape (a primitive with a colour and optionally a static or dynamic body or a trigger), SendEvent (runs a custom event in another entity's graph), BroadcastEvent |
| Input | InputAction and InputKey (Held, Pressed, Released; actions from Project Settings > Input), InputAxis (two actions as -1..1), MouseDelta |
| Physics | AddImpulse, SetVelocity, GetVelocity, Raycast, MoveCharacter and CharacterInfo (CharacterController) |
| Audio, effects, UI, world | PlaySound, SpawnEffect, SetUIText, SetTimeOfDay, Quit, DeltaTime |

They call the engine through the script ABI (`include/ignis/script.h`), the same functions Rust and C scripts use. Tools that build graphs
with engine nodes call `register_engine_nodes()` first (`script/graph_system.h`).

## Functions

A function is a chain you call from many places. A graph declares its functions (name, **parameters** and **results**, each with a name
and a type); the chain starts at the function's **FunctionEntry** node, whose outputs are the parameters, and ends at a
**FunctionReturn**, whose inputs are the results. A **CallFunction** node runs it: its inputs are the parameters, its outputs the results,
and execution continues from its Out once the function returns. A function can return from several places (each needs a FunctionReturn),
can use the graph's variables and can call itself (at most 32 calls deep). If the chain ends without a FunctionReturn, the results are
their defaults. The three nodes' pins follow the function's signature: change the signature and links to pins that went away are dropped.

In the editor, the details pane's **Functions** list adds a function (with its entry and return already linked), edits its name,
parameters and results, and places Entry / Return / Call nodes; the canvas menu's *Call* submenu calls one. From C++,
`Instance::call(name, args, &results)` runs a function of a running graph.

```json
"functions": [{"name": "Launch", "inputs": [{"name": "Target", "type": "Entity"}], "outputs": [{"name": "Count", "type": "Int"}]}]
```

Compile errors: a function node naming no declared function, a function with two FunctionEntry nodes, a call to a function that has
no entry (a function without one is a warning).

## The sample project

`samples/projects/graph-playground` is made of graphs only (no Rust or C): `arena.igscript` spawns three balls with a `SpawnBall(X)`
function called from a ForLoop, `pad.igscript` gives the pad its look and launches whatever enters its trigger through a
`Launch(Target) -> Count` function that counts launches in a variable, and `ground.igscript` gives the ground its look. Open it in the
editor's Scripting workspace to see and change them, or run it:

```bash
ignis_run --project samples/projects/graph-playground/.ignisproject
```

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
