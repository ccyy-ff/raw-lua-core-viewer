# raw_view

`raw_view` is a Windows Qt Widgets viewer for raw Lua core heap dumps.

It does not generate a giant HTML file. The GUI calls WSL/GDB to export a TSV,
imports the TSV into a SQLite cache, and then queries the cache on demand.

## Requirements

- Windows with WSL enabled
- `gdb` available inside WSL
- Matching Linux binary and core file
- Qt Widgets + Qt SQL SQLite driver
- CMake

## Build

```powershell
cmake -S . -B build
cmake --build build --config Release
```

`gdb/raw_dump.py` is copied next to the executable during the build.

## Usage

1. Start `raw_view.exe`.
2. Drag the Linux binary into the Binary box.
3. Drag the core file into the Core box.
4. Keep `lua_state` as `auto` unless you need a specific expression.
5. Click `Start Analysis`.

The program runs:

```text
wsl.exe gdb -q --batch <binary> <core> ...
```

The generated TSV and SQLite cache are written to the selected output directory.

## Views

- `Overview`: object, edge, root, and byte totals, metadata, and type aggregation.
- `Top Containers`: filter table, dict, list, proxy, class, and instance
  objects; choose the result count and sort by memory, entries, load, incoming
  references, or outgoing references. Rows include container reference counts,
  incoming names, eight type-diverse key/value samples, available exact value
  type distributions, and one shortest root path. Clicking an address copies it
  and opens the object in `Addr Search`.
- `Addr Search`: object details, samples, outgoing refs, and complete incoming
  refs. Address-bearing sample/reference cells navigate directly to the target;
  the back button walks the address history.
- `Refs Search`: a one-hop `Incoming | Focus | Outgoing` relationship view.
  It supports type filters, memory/reference/type/address sorting, result limits,
  persistent connectors, hover details, back/forward navigation, address copy,
  and direct navigation to `Addr Search`.
- `Flame`: builds a full precise path-aggregated flame graph in a background thread. While it is not ready, the UI shows a loading message.

## Performance Notes

The GUI uses a fixed sample limit of `16`. Samples are selected with a bounded,
deterministic streaming reservoir: the first eight entries seed the result,
later entries replace samples across the scan, and a new key/value type
combination preferentially replaces a duplicated combination. `edge_limit` is configurable in the
top toolbar; `0` means unlimited.
`min_scan_bytes` defaults to `1`. This scans every regular dict but skips
dict/list proxy contents; proxy objects are still recorded. Setting it to `0`
also scans proxy contents and can substantially increase analysis time.

Start Analysis reports three stages: WSL/GDB TSV export, SQLite import/indexing,
and cache/view loading. Long GDB and SQLite import stages emit a heartbeat every
30 seconds with elapsed time and available progress counters.

Strings remain in object records and samples, and string keys remain as labels
on non-string value edges. No edge whose target is a string is written to the
TSV.

上述内容由AI总结
