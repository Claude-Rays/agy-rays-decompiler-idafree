# Agy-Rays Decompiler for IDA Free/Pro

**Decompile a function with the models of the Antigravity CLI (Gemini, Claude...), working from the disassembly.** A native plugin for IDA Free/Pro 9.5+: it needs neither Hex-Rays nor IDAPython, so it aims to give IDA Free readable C for x86/x64 functions.

Agy-Rays is a fork of [*Claude-Rays Decompiler for IDA Free/Pro*](https://github.com/Claude-Rays/claude-rays-decompiler-idafree) that runs the queries through the [Antigravity CLI](https://antigravity.google) (`agy`) instead of the Claude Code CLI. Because Gemini's safety filters block vulnerability-discovery prompts, Agy-Rays keeps only the decompiler (`Decompile`), leaving out the security-analysis and patch commands of Claude-Rays (and the security assessment of the Diaphora-ng diff API). Both plugins can be installed side by side.

![The view of a decompiled function](screenshots/decompile.png)

> **Note:** So far the plugin has only been tested on Windows, with IDA Free 9.4 and 9.5, and x86/x64 binaries. It is a native plugin built with the current SDK, so it should work in IDA Pro too.

An example of a `Decompile` query, from the command to the view:

![Decompiling a function with Agy-Rays Decompiler](screenshots/decompile.gif)

It has a Ghidra sibling, [Agy-Rays Decompiler for Ghidra](https://github.com/Claude-Rays/agy-rays-decompiler-ghidra), with the same prompts, validation and cache, and it is the engine behind the diff of pseudo-code in [Diaphora-ng for IDA Free/Pro](https://github.com/Claude-Rays/diaphora-ng-idafree).

## Motivation

The idea came while designing an IDA Free version of [aidapal](https://github.com/atredispartners/aidapal), the plugin by Atredis Partners that sends the decompiled code of a function to a local model trained for the task and gets back a name, a comment and variable names. That was two years ago, with a model trained for one job. Why not use what today's large models can do instead, and go one step further: let them write the C itself, from the disassembly, in an IDA Free that has no decompiler a plugin can use?

It is also the opposite of the MCP servers for IDA, such as [ida-free-mcp](https://github.com/0xshlomil/ida-free-mcp). Those connect IDA to the model: the model drives IDA through tools and decides what to look at. Agy-Rays Decompiler connects the model to IDA: the plugin collects the context of one function deterministically, asks the model to decompile it, validates the answer against the database and shows it in an IDA view, like a decompiler would.

### What you give up

- **The reverser's own work.** In IDA, understanding a function usually means renaming functions, variables and structures, retyping and commenting until the code reads well, and IDA keeps all of it. Here the model does that step in one go: you get higher-level code, with the names, types and structures the model chose, instead of building them yourself.
- **The view is read-only.** You cannot rename or retype in it. You can still follow the code: a double-click on a callee opens its own view, Shift+double-click and a double-click on a line jump to the disassembly. What you rename or retype in the database is part of the context of the next query; a cached result whose callees were renamed is marked `STALE`, and *Regenerate* picks up the new names. The only thing the plugin writes back is the summary, as the function comment, when you ask for it.

### Not an act of faith

- The output is **plausible, not proven**. The model reconstructs the C from the disassembly; the validator checks calls, basic blocks and addresses against the database, not the semantics. Treat the code as a strong hypothesis to confirm in the listing, especially on hostile binaries, which can also try to mislead the model.
- The disassembly and the names in the database **leave your machine** (see [Privacy and quota](#privacy-and-quota)).

## What it does

- **Decompile.** The plugin collects the function's context from the database (an annotated listing by basic block, the stack frame, callees, call sites, data and types) and asks the model, through the [Antigravity CLI](https://antigravity.google), for the C. The answer opens in a colored, navigable view, like a Hex-Rays pseudocode window.
- **Validate.** The model tags every statement with the address of its first instruction (`/*0x401020*/`). The plugin checks those addresses against the database: missing calls, basic blocks without code and addresses outside the function become warnings in the header of the view. The same addresses let you jump from any line to the listing. The view hides them by default.
- **Cache.** Results are stored in the database, so each function is queried once. Views are saved with the IDA desktop and reopened from the cache.
- **Diff of two versions.** A C API lets [Diaphora-ng for IDA Free/Pro](https://github.com/Claude-Rays/diaphora-ng-idafree) ask for both versions of a changed function, decompiled and aligned in one query, with the list of changes.

## Requirements

- IDA Free/Pro 9.5+ on Windows, x86/x64 binaries.
- The [Antigravity CLI](https://antigravity.google) (`agy`), installed and signed in: run `agy` once in a terminal and sign in with your Google account. Tested with CLI 1.5.20.
- A Google account, the only account the plugin needs.
- An Antigravity plan: the queries count against the model quota of your plan (`agy /usage`). No API key or other credential is stored by the plugin: it runs the `agy` CLI, which uses your own sign-in.

## Build

Requirements (Windows):

- Visual Studio 2022 with the *Desktop development with C++* workload
- CMake ≥ 3.25 and Ninja (both ship with Visual Studio)
- The IDA SDK matching your IDA version (e.g. [HexRaysSA/ida-sdk](https://github.com/HexRaysSA/ida-sdk)), with the `IDASDK` environment variable pointing to it

```bat
set IDASDK=C:\path\to\ida-sdk
build.bat          :: incremental build
build.bat clean    :: build from scratch
```

`build.bat` loads the VS 2022 Developer Command Prompt (x64) and runs CMake + Ninja. The plugin ends up in `bin\agyrays-decompiler.dll`, linked with the static CRT (`/MT`), so it does not need the VC++ redistributable.

## Install

Copy `agyrays-decompiler.dll` to the `plugins` folder of your IDA installation (e.g. `C:\Program Files\IDA Free 9.5\plugins\`, needs admin) or to `%APPDATA%\Hex-Rays\IDA Pro\plugins\`. It can live next to `clauderays-decompiler.dll`: the two plugins have different names, menus, shortcuts, settings and caches.

Keep the file name `agyrays-decompiler.dll`: Diaphora-ng finds the plugin at run time by its DLL name.

## Usage

In the disassembly view, right-click > `Agy-Rays Decompiler/Decompile`, or press **Ctrl+Alt+F5**.

The `Agy-Rays Decompiler: <function>` view opens at once and shows the status. While the model works, an IDA wait box shows which function is being decompiled and with which model; its **Cancel** button kills the query. A query usually takes from a few seconds to a couple of minutes, depending on the size of the function and on the model.

| Where | Actions |
|---|---|
| Disassembly / pseudocode | `Decompile` (uses the cache), `Other model/<model>` (ignores the cache), `Show collected context` (prints to Output what would be sent, without sending anything), `Cancel`, `Settings...` |
| Agy-Rays Decompiler view | `Decompile`, `Regenerate` (ignores the cache), `Regenerate with other model/<model>`, `Apply summary as function comment` (asks before replacing an existing comment; undoable), `Copy code`, `Cancel`, `Settings...` |
| Edit > Plugins > Agy-Rays Decompiler | Decompile the current function, or open the settings |

**Navigation:**
- **Double-click on another function** (including qualified or templated C++ names such as `ns::Class<T>::Method`) opens its Agy-Rays Decompiler view, as Hex-Rays does. The result comes from the cache, or from a new query; the wait box lets you cancel it. Each function opens in its own tab.
- **To the disassembly:** library functions, thunks and imports go there, and so does any **Shift+double-click**.
- **Elsewhere:** a double-click on a data item jumps to it. Anywhere else on a line, it jumps to that line's address in the disassembly, or to the address of the closest line above that has one. This works whether or not the annotations are shown.

**Persistence:** like the Hex-Rays views, the open Agy-Rays Decompiler views are saved with the IDA desktop when the database is closed, and reopened from the cache, in the same place, when it is opened again. Nothing is queried: a function whose cached result is gone shows a note instead.

### The view header

```c
// Agy-Rays Decompiler: C reconstructed by Gemini 4 Neon (gemini-4-neon, effort medium, 2026-11-30 19:20) from the disassembly. ...
// Usage: 6382 input / 367 output tokens (216 thinking), counted against your Antigravity plan quota.
// Context asked by the model: 1 extra round(s).
// WARNING: ...      validator warnings
// UNCERTAIN 0x...:  doubts declared by the model itself
// STALE: ...        the names of the called functions changed since the result was generated
```

- `gemini-4-neon`: the model requested; if the CLI reports another model as the one that answered, it follows an arrow (`requested -> answering`).
- `effort medium`: the level passed with `--effort`.
- `Usage`: input and output tokens summed over all rounds; the thinking tokens are part of the output.

Next comes the function's header comment (what it does, parameters, notes), then the code, with analysis comments and, when needed, the structures the model inferred.

## Settings

Stored in the IDA registry, subkey `AgyRaysDecompiler`.

- **Antigravity CLI path:** `agy` by default, looked up in `PATH` and in `%LOCALAPPDATA%\agy\bin` (where the installer puts it); or a full path.
- **Default model:** **gemini-4-neon** (Gemini 4 Neon, effort `medium`), from the catalog in `src/models.cpp` (see [Models](#models)).
  - *Extra models* takes IDs that are not in the catalog, without rebuilding (`agy models` lists the ones your account can use). The `Other model` menus offer the catalog plus these extras.
- **Effort** (`agy --effort`): `auto` uses the catalog default of each model, or a forced level from `low` to `max`, lowered to the highest level the model accepts. For a model outside the catalog whose ID already names an effort (`...-high`), `--effort` is not passed. The effort used is cached and shown in the view.
- **Timeout** per answer (300 s), **maximum instructions** (1500), **context budget** (60000 characters) and **shortcut** (Ctrl+Alt+F5).
- **Verbose:** full input and output, size of each section, token usage and `need_more` rounds in the Output window.
- **Show address annotations:** shows the `/*0x...*/` annotations as the model wrote them (off by default). Changing it redraws the open views.
- **Keep the Antigravity conversations of the queries** (off by default): off deletes the conversation of each query when it ends (`agy conversations clean`), so they do not pile up in `agy conversations list`.

### Models

The built-in catalog (the first one is the default):

| ID | Name | Efforts | Auto effort |
|---|---|---|---|
| `gemini-4-neon` | Gemini 4 Neon | low, medium, high, xhigh | medium |
| `gemini-4-carbon` | Gemini 4 Carbon | low, medium, high | medium |
| `gemini-4-hydrogen` | Gemini 4 Hydrogen | low, medium, high, xhigh | high |
| `claude-opus-5-5` | Claude Opus 5.5 | low, medium, high | medium |
| `claude-sonnet-5-5` | Claude Sonnet 5.5 | low, medium, high | high |

Other models of your account can be added in *Extra models*.

### Choosing a model

These measurements were made with the original Claude-Rays (Opus and Sonnet through the Claude Code CLI); they have not been measured again with the models of Antigravity. The same MSVC C++ function (about 120 instructions) was decompiled by IDA's cloud decompiler and by several models:

- **Opus 5.5, effort `medium`:** the most readable and the most faithful to the binary. It recognized the Windows types (`WAVE_MAPPER`, `WAVEFORMATEX`), worked out the COMDAT folding of destructors, and read `xchg` as an atomic store.
- **Sonnet 5.5, effort `high`:** it writes idiomatic C++ that drifts further from the binary, and it made a mistake (an undeclared variable).

A function with 70 basic blocks was decompiled by Opus 5.5 medium in a single round: the logic of every branch matched the cloud decompiler, the structures were declared, no warnings.

## How it works

| File | Role |
|---|---|
| `src/collector.cpp` | Context collector: header, stack frame, a **listing annotated by basic block** (successors, block kind, loops from dominators), switches, called functions (with the full listing of small unnamed ones), call sites, data and types. It enforces the budget by trimming, in order: small callee listings, call sites, types, data. It also serves the `need_more` rounds, in which the model asks for more context. |
| `src/insn_facts.cpp` | x86/x64 instruction facts: the signedness of each conditional jump (with the instruction that set the flags; float compares), the size and extension of each memory access, calls (`noreturn`, indirect, result used or ignored, tail calls), and constants (ASCII characters, named addresses). |
| `src/insn_table.cpp` | Mnemonic tables, with no IDA dependency. |
| `src/backend.cpp`, `src/process.cpp` | The `agy` call: stream-json in and out (`--input-format`/`--output-format stream-json`, `--agent`, `--model`, `--effort`, `--json-schema`), the prompt written to stdin, the system prompt in a custom agent (`%TEMP%\agyrays\.agents\agents\agyrays-<hash>\agent.md`) whose only tool is `finish`, which delivers the structured output of `--json-schema`: the schema `{summary, prototype, code, uncertain, need_more}`. The conversation is deleted afterwards (`agy conversations clean`) unless you keep it. The answering model and the tokens come from the CLI events. `src/process.cpp` runs the CLI without a console window, in a job object, so *Cancel* kills it with its children. |
| `src/models.cpp` | Model catalog (ID, name, accepted effort levels, auto effort). |
| `src/validate.cpp` | Validation (see below). |
| `src/cache.cpp` | Cache in the `$ agyrays` netnode, one JSON blob per function. If the bytes change, the entry is dropped; if only the callee names change, it is shown as stale. It stores the requested and the answering model, the effort and the tokens (thinking included). |
| `src/view.cpp` | Read-only colored view and navigation. It takes the `/*0x...*/` annotations out of the code (keeping the address of each line) and indents it again from the braces. Saved with the desktop and restored from the cache. |
| `src/agyrays.cpp` | Actions, settings, worker threads and the wait box. Up to **2 `need_more` rounds** (5 requests per round). |
| `src/pair.cpp` | The diff of two versions of a function for Diaphora-ng, in a single query, with its own prompt and schema. The cache is the `$ agyrays diff` netnode. |
| `src/api.cpp` | The C API for other plugins (see below). |

### Validation

The validator runs nothing. It checks the answer against the database and writes one `WARNING` per problem:

- **Missing calls.** Every call in the listing must appear in the code, under its mangled name, its demangled name (with and without template arguments, or its last component), or the name without `__imp_` or IDA's `_N` suffix. If the model renamed the callee (e.g. a COMDAT-folded destructor), an annotation right before each call in its basic block is enough. Destructors (implicit in C++), `_CxxThrowException` when the code has a `throw`, and compiler helpers (stack cookie, CFG, `chkstk`) are not required.
- **Blocks without annotations.** Every basic block must contain an annotated address, except trivial blocks (jumps, nops, epilogues) and pieces of an expression (`a || b`, `c ? x : y`) reached from covered blocks.
- **Annotations outside the function**, or annotations that do not point to an instruction.

## C API

`agyrays-decompiler.dll` exports three functions. [Diaphora-ng for IDA Free/Pro](https://github.com/Claude-Rays/diaphora-ng-idafree) finds them at run time with `GetProcAddress`, so neither plugin links against the other:

```c
int   agyrays_api_version(void);                        // 1
char *agyrays_diff_functions(const char *request_json); // main thread; shows the wait box
void  agyrays_free(char *p);
```

The request names the function of the open database (version A) and carries the other version (B), as Diaphora exports it:

```json
{
  "a": { "ea": "0x140001230" },
  "b": {
    "name": "...", "demangled": "...", "prototype": "...", "image_base": "0x140000000",
    "blocks": [ { "address": "0x140001200", "succs": ["0x..."],
                  "lines": [ { "address": "0x140001200", "text": "mov rax, rsp", "comment": "" } ] } ],
    "calls": [ { "address": "0x...", "name": "...", "prototype": "..." } ],
    "constants": [ "..." ], "comment": "...", "source": "..."
  },
  "a_is_new": true,
  "asm_diff": [ "@@ ... @@", "-...", "+..." ],
  "force": false
}
```

Version A gets the full collector; version B has less context (no frame, types or call sites). `asm_diff` is the diff of the cleaned assembly, which keeps the model from inventing or missing changes. `a_is_new` says which side is the new version, and `force` skips the cache. The response:

```json
{
  "ok": true, "error": "",
  "old": { "summary": "...", "prototype": "...", "code": "...", "lines": [...], "uncertain": [...] },
  "new": { "summary": "...", "prototype": "...", "code": "...", "lines": [...], "uncertain": [...] },
  "changes": [ { "kind": "added|removed|modified|compiler", "old_addresses": ["0x..."], "new_addresses": ["0x..."],
                 "description": "..." } ],
  "warnings": [ "..." ],
  "model": "gemini-4-neon", "effort": "medium",
  "usage": { "input_tokens": 0, "output_tokens": 0, "thinking_tokens": 0, "cost_usd": 0.0 },
  "cached": false
}
```

Each side carries its code twice: as the model wrote it (`code`) and shaped the way the view shows it (`lines`), without annotations and with the address of each line. The model and effort are the ones in *Settings*; `need_more` is disabled for this query. In `usage`, `output_tokens` includes `thinking_tokens`, and `cost_usd` is always 0: the Antigravity CLI reports no cost, and the member is kept for compatibility.

## Privacy and quota

The disassembly of the function, its context and the names in the database leave your machine and go to Google through the Antigravity CLI (and to the model provider, e.g. Anthropic for the Claude models): do not use the plugin on binaries you may not share.

Each decompilation, and each `need_more` round, is a full query against the model quota of your Antigravity plan. Thanks to the cache, each function is queried once. A double-click on a function that has not been decompiled yet starts a new query.

## License

Agy-Rays Decompiler is released under the Apache License 2.0; see [LICENSE](LICENSE) and [NOTICE](NOTICE).
