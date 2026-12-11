# Game AI

`engine/ai/` (namespace `ignis::ai`) gives entities a brain: a **blackboard**, **behaviour trees** and **state machines** loaded from JSON, **perception** (sight, hearing, memory), and the glue to the navigation system, the editor and scripts.
Try it: `ignis_run --scene samples/assets/ai_scene.json --cam 0,40,40 --look 0,0,0` (a patrolling guard chases a hero), the **Pathfinding Demo** sample (guards that patrol, investigate noises and chase; a Rust-implemented `call_out` action), or `ignis_editor --ai-demo --simulate 240`.

## Scene components

| Component | What it does |
|---|---|
| `AIAgent` | Runs a tree: `file` (an `.ignisai` document, relative to the scene or project folder) and `tree` (a name in it). `interval` ticks every N seconds (0 = every frame), `enabled`, `seed`. Outputs: `status` of the last tick (0 failure, 1 success, 2 running), `ticks`. |
| `AIPerception` | Eyes and ears: `sight_range`, `sight_angle` (full cone, degrees), `eye_height`, `near_range` (sees anything this close regardless of the cone), `hearing_range`, `memory` (seconds the last known position is kept), `hear_hold`, `interval` (perception rate), `target_mask` (which `AITarget.team` bits it cares about), `occluder_mask` (physics layers that block sight). Line of sight is a physics ray cast from the eye to the target's aim point. |
| `AITarget` | Something that can be perceived: `team` bit, `visibility` (multiplier on sight range; below 1 sneaks), `noise` (hearing radius of its constant noise, 0 = silent), `height` (aim point above its origin). |

The agent's `Transform` position is its feet; its -Z axis is "forward" for the cone (a `NavAgent` turns to face its motion).

## The blackboard

Each agent has its own key / value store (bool, number, vec3, entity, text). The system keeps these keys current before every tick:

`self`, `self_pos`, `time`; with an `AIPerception`: `visible`, `has_target`, `target` (entity; remembered while `has_target`), `target_pos` (last known position), `target_dist`, `since_seen`, `heard`, `heard_pos`; with a `NavAgent`: `nav_state` (0 idle, 1 moving, 2 arrived, 3 no path, 4 off-mesh, 5 lost), `nav_remaining`. Trees add their own (`set` nodes, actions); a tree's `"blackboard": {...}` gives initial values. Scripts read and write the blackboard through `ai_bb_*`.

## Documents and nodes

```json
{"format": "ignis-ai", "version": 1, "trees": {"guard": {"blackboard": {"alarm": false}, "root": { ...node... }}}}
```

| Node (`type`) | Behaviour |
|---|---|
| `sequence`, `selector` | Children left to right; stop at the first failure / success. Running children resume where they were. `"reactive": true` re-evaluates from the first child every tick and aborts a running later branch when an earlier one takes over (or an earlier check fails). |
| `parallel` | All children each tick. `"policy": "all"` (default) succeeds when all do, fails on the first failure; `"any"` succeeds on the first success. |
| `random` | One randomly chosen child per activation (`"weights"` optional). |
| `inverter`, `succeeder`, `failer` | Decorators over `"child"`. |
| `repeat` / `retry` | `"count"` times (0 = forever) / until the child succeeds. |
| `cooldown`, `timeout` | `"seconds"`; cooldown fails while cooling down after the child ran, timeout aborts a child that runs too long. |
| `if` | `"checks"`; runs `"child"` while they hold. Reactive by default: aborts the child and fails when they stop holding (`"reactive": false` checks only at the start). |
| `wait` | `"seconds"` plus up to `"random"` extra. |
| `condition` | `"checks"` (all must hold). |
| `set` | `"key"` with `"value"` (number, bool, text, `[x,y,z]`) or `"from"` another key; `"op"`: `assign` (default), `add`, `erase`. |
| `action` | Runs a named action (below). Every other field is an argument. |
| `subtree` | `"tree": "other"` inlines another tree of the document at load. |
| `state_machine` | `"states": [{"name", "node", "transitions", "final"}]`, `"any"`: transitions tried from every state, `"initial"`, `"state_key"`: blackboard key that receives the current state's name. A transition is `{"to", "checks", "after", "on"}`: it fires when its checks hold, the state has lasted `after` seconds, and the state's node just finished as `on` says (`success`, `failure`, `finish`). A finished state node restarts. |

A **check** is `{"key": "hp", "op": "<=", "value": 0}` (ops `== != < <= > >= set unset true false`; `"other": key` compares with another key) or the shorthand `"has_target"` / `"!has_target"`. Any node may carry a `"name"` (`"label"` on action nodes) that editor views show. Loading rejects unknown nodes, bad checks, subtree cycles and dangling state names, naming the tree and the problem.

## Actions

Built in (they need a `NavAgent` on the entity unless noted):

| Action | Arguments | |
|---|---|---|
| `move_to` | `key` (vec3 or entity key) or `to: [x,y,z]`, `range` | Runs until the agent arrives (or is within `range` metres); fails if there is no path. Follows a moving target (re-plans when it moved 0.25 m). Aborting stops the agent. |
| `stop` | | |
| `face` | `key` / `to`, `speed` (deg/s), `tolerance` (deg) | Turns in place (no NavAgent needed). |
| `pick_point` | `key`, `radius`, `around` (`"self"` or a vec3 key) | A random reachable point on the navmesh. |
| `patrol_next` | `prefix`, `key` | The next entity whose name starts with `prefix` (sorted by name, cycling) becomes `key`. |
| `set_speed` | `value` | |
| `emit_sound` | `loudness` | A noise at the agent's position that other agents can hear. |
| `log` | `text` | Appended to `AISystem::log` (and printed by `ignis_run` at the end). |

Anything else goes to the **script**: `Script::ai_action` in Rust (or `ignis_script_ai_action` in C) gets the name, the node's fields, the agent, `first` (first update of this run) and the `phase` (`Abort`: the tree dropped it while running; clean up) and returns Success / Failure / Running. Unknown names with no script fail and are reported once.

## Scripts

Host functions (C header `include/ignis/script.h`, Rust methods on `Context`); they exist only if the host's `size` covers them:

* `ai_bb_get` / `ai_bb_set` / `ai_bb_erase` — the agent's blackboard (`BbValue` in Rust; `ai_get_f64`, `ai_get_bool`, `ai_get_vec3` shortcuts). An agent has a blackboard after its first tick.
* `ai_emit_sound(pos, loudness, source)`, `ai_agent(agent)` (tree status, what perception sees and hears), `ai_set_tree(agent, file, tree)`.
* The plugin's optional export `ignis_script_ai_action` (Rust: override `Script::ai_action`; `AiCall::args` reads the node's fields).

## Editor

*AI* panel (docks beside Navigation): the selected agent's tree with live node status while the simulation plays (green running, blue succeeded, red failed, grey idle; the active state is marked), its blackboard and perception, tree choice, **Reload**, **New from template**, and a JSON editor (**Apply** validates and swaps the tree in the running simulation, **Save document** writes the file). *View > AI gizmos* draws sight cones, near / hearing radii, noise radii and what each agent sees or remembers; *AI state labels* floats the current state over each agent while simulating.

## Order of work

Per frame: `AISystem::update` (perception, then trees) runs before `NavSystem::update` so the destinations the trees set apply in the same frame. `ignis_run` and the editor's simulation do this.

## Limits

* Decisions are per agent; there is no shared squad blackboard (use scripts or a common entity).
* Sight is a single ray to the target's aim point; hearing ignores walls.
* Trees are edited as JSON; there is no node graph editor.
