# Raw Lua Core Viewer

Raw Lua Core Viewer 是一个面向 Windows 的离线 Lua Core 内存分析工具。它以匹配的 Linux Binary 和 Core 文件为输入，通过 WSL/GDB 读取 Lua 运行时对象，导出 TSV，再导入 SQLite，由 Qt 桌面界面按需查询和展示。

项目不依赖浏览器或 pprof，也不要求目标进程在运行时开启 HTTP 服务。它适合在程序已经退出、崩溃或只能取得 Core 文件的场景下，排查大容器、容量异常、引用关系和无法追溯到已知 Lua 根的对象子图。

## 项目链接

- GitHub: <https://github.com/ccyy-ff/raw-lua-core-viewer>
- 最新版本: <https://github.com/ccyy-ff/raw-lua-core-viewer/releases/latest>
- Windows v0.1.0: <https://github.com/ccyy-ff/raw-lua-core-viewer/releases/tag/v0.1.0>

## 核心能力

- 输入 Binary + Core，自动或手工指定 `lua_State`。
- 遍历 Lua GC 对象链，记录对象地址、类型、估算字节数和结构信息。
- 分析 `table`、`dict`、`list`、代理容器、class、instance、function 等对象。
- 展示全局对象统计、类型统计和分析元数据。
- 按类型、数量和排序方式查看 Top Containers。
- 按地址查看对象详情、Key/Value 样本和一跳引用。
- 以 `Incoming | Focus | Outgoing` 图形查看一跳引用关系。
- 构建完整容器关系火焰图，并单独标识无法从已知根到达的 ORPHAN 子图。
- 将 TSV 导入 SQLite，避免生成超大的静态 HTML，并支持重复查询。
- 在耗时阶段每 30 秒输出对象数、TSV 大小、SQLite 大小等进度。

## 不属于当前能力

以下信息无法仅凭当前 Binary + Core 快照可靠恢复：

- 历史分配调用栈和每次创建的业务代码行。
- 容器历次 rehash/resize 的时间和代码行。
- CPU 火焰图或运行期耗时统计。
- 两份 Core 的自动差异对比。
- 分配器精确 retained size、RSS 归属和释放历史。

这些能力需要运行时插桩、采样器、分配器 profile 或多快照数据支持。

## 工作流程

```text
Binary + Core
      |
      v
Windows Qt GUI
      |
      v
wsl.exe + gdb + gdb/raw_dump.py
      |
      v
TSV: META / OBJ / SAMPLE / VTYPE / ROOT / EDGE
      |
      v
SQLite cache
      |
      +--> Overview
      +--> Top Containers
      +--> Addr Search
      +--> Refs Search
      +--> Container Flame
```

分析分为三个阶段：

1. WSL/GDB 加载 Binary 和 Core，定位 `lua_State`，遍历对象并导出 TSV。
2. Qt 将 TSV 流式导入 SQLite，并创建查询索引。
3. GUI 打开 SQLite，加载统计信息和各分析视图。

## 环境要求

运行发布包需要：

- Windows 10 或 Windows 11。
- 已安装并可运行 WSL。
- WSL 内已安装 `gdb`。
- 与 Core 严格匹配的 Linux Binary。
- Binary 或独立调试文件包含足够的 DWARF 类型信息，使 GDB 能识别 `lua_State`、`global_State`、GCObject 和容器结构。

源码构建还需要：

- CMake 3.16 或更高版本。
- 支持 Qt Widgets 和 Qt SQL SQLite 驱动的 Qt 5/Qt 6。
- C++17 编译器；Windows 发布包当前使用 Qt MinGW 工具链构建。

在 WSL 中检查 GDB：

```bash
gdb --version
```

## 快速开始

1. 从 [Releases](https://github.com/ccyy-ff/raw-lua-core-viewer/releases) 下载 `raw_view-windows-x64.zip`。
2. 完整解压 ZIP，不要只单独复制 `raw_view.exe`。
3. 运行 `raw_view.exe`。
4. 将 Linux Binary 拖入 `Binary` 输入框。
5. 将 Core 文件拖入 `Core` 输入框。
6. 保持 `lua_state=auto`，选择输出目录。
7. 首次分析建议保持 `edge_limit=0`、`max_objects=8000000`。
8. 点击 `Start Analysis`，在底部日志中观察三个阶段。

也可以在不重新运行 GDB 的情况下点击 `Open TSV`，导入已有 TSV 并生成新的 SQLite 缓存。

## 顶部参数

| 参数 | 默认值 | 说明 |
|---|---:|---|
| `Binary` | - | 生成 Core 的 Linux 可执行文件，必须与 Core 匹配。 |
| `Core` | - | Linux Core 文件。 |
| `lua_state` | `auto` | 自动定位或输入可被 GDB 解析的表达式/地址。 |
| `Output Dir` | 用户文档目录 | TSV 和 SQLite 的输出目录。 |
| `min_scan_bytes` | `1` | 仅对达到阈值的普通 dict 扫描内容；设为 `0` 时还会扫描 dict/list proxy 内容。 |
| `edge_limit` | `0` | 单个容器允许写出的边数；`0` 表示不限制。 |
| `max_objects` | `8000000` | GC 对象遍历上限，防止损坏链或超大 Core 无限扫描。 |

### 完整性与速度取舍

- `edge_limit=0` 才不会因为边数上限主动截断容器引用。
- `min_scan_bytes=0` 会扫描代理容器内容，引用图最完整，但分析时间和 TSV 大小可能明显增加。
- 默认 `min_scan_bytes=1` 会扫描所有字节数大于等于 1 的普通 dict，但跳过代理容器内容。
- 火焰图检测到非零 `edge_limit` 或 `min_scan_bytes` 时会提示引用边可能不完整。

## `lua_State` 自动定位

`gdb/raw_dump.py` 的 `auto` 模式按顺序尝试以下表达式：

```text
&_LUA_LX_RECORD->l
_LUA_LX_RECORD->l
g_test_L
globalL
```

每个候选都必须满足：

1. 能转换成 `lua_State *` 并解引用。
2. `lua_State.l_G` 能得到有效的 `global_State *`。
3. `global_State` 中存在非空的 `allgc` 或兼容字段 `rootgc`。

如果项目没有这些全局符号，可在 `lua_state` 输入框中填写：

- 一个十六进制地址，例如 `0x7f...`；或
- 一个 GDB 可解析的表达式，例如 `my_runtime->main_state`。

工具不会在整个地址空间中盲扫 `lua_State`，因此自动候选不匹配时必须手工提供地址或表达式。

## GDB 导出逻辑

脚本利用 GDB Python API 和 Binary 中的调试类型信息直接读取 Core 内存：

1. 解析 `lua_State`，通过 `l_G` 找到 `global_State`。
2. 从 `allgc` 或兼容字段 `rootgc` 开始遍历 GCObject 链。
3. 读取对象类型标签 `tt`，映射为 string、table、dict、list、function 等类型。
4. 根据对象类型读取内部结构，估算对象字节数、entries、capacity 等信息。
5. 对 table/list/dict/thread 扫描 Key/Value 或栈槽，生成样本、类型分布和引用边。
6. 写入初始根：`global_State.mainthread`、`global_State.l_registry`，以及结构存在时的 `lua_State.l_gt`、`lua_State.env`。
7. 每 10,000 个对象刷新 TSV 并向 GUI 报告进度。

脚本使用类型和指针缓存，避免对相同 DWARF 类型重复执行 `gdb.lookup_type`。

## 样本与字符串策略

- 每个可扫描容器固定保留最多 16 条 Key/Value 样本。
- 样本采用有界流式选择，不保存整个容器的所有键值。
- 前 8 条记录先填充结果，后续扫描会进行分散替换；新的 Key/Value 类型组合优先替换重复组合。
- `VTYPE` 是扫描容器内容时得到的完整 Value 类型计数，不等同于 16 条样本的类型统计。
- string 对象仍写入对象表，也可显示在 Key/Value 样本中。
- 指向 string 的边不写入 TSV，以降低数据量。
- 当 Key 是 string、Value 是非 string GC 对象时，string 内容仍作为边标签保留，便于识别业务 Key。

## TSV 格式

TSV 是 GDB 导出阶段与 GUI 之间的中间格式。每行首列是记录类型：

| 标签 | 主要字段 | 含义 |
|---|---|---|
| `META` | key, value | `lua_State`、`global_State`、参数、总字节数、对象数等元数据。 |
| `OBJ` | addr, type, bytes, extra | 单个 Lua/GC 对象。 |
| `SAMPLE` | obj_addr, key, value, key_type, key_addr, value_type, value_addr | 容器 Key/Value 样本。 |
| `VTYPE` | obj_addr, type, count | 容器 Value 类型的全量计数。 |
| `ROOT` | to_addr, label | 已知 Lua 根到对象的入口。 |
| `EDGE` | from_addr, to_addr, label | 对象之间的有向引用边。 |

TSV 和 SQLite 可能包含业务字符串、对象地址和结构名称，应按敏感诊断数据管理，不建议上传到公开仓库或公共网盘。

## SQLite 数据模型

TSV 导入后生成以下表：

| 表 | 用途 |
|---|---|
| `meta` | 分析参数和汇总元数据。 |
| `objects` | 对象地址、类型、估算字节数和扩展信息。 |
| `samples` | 容器 Key/Value 样本和可跳转地址。 |
| `value_types` | 每个容器的 Value 类型分布。 |
| `edges` | 有向引用边。 |
| `roots` | 已知 Lua 根。 |
| `types` | 按对象类型聚合的数量和字节数。 |

当前创建七个查询索引：对象类型、对象字节数、样本对象地址、Value 类型对象地址、边的 From、边的 To、根的 To。SQLite 缓存用于按需查询，避免把百万级对象一次性加载进 GUI。

## 页面说明

### Overview

合并展示总体统计、Metadata 和 Types：

- 对象数量、引用边数量、根数量和估算总字节数。
- `lua_State`、`global_State`、导出参数和对象数。
- 每种对象类型的数量与估算字节数。

先确认 `objects_dumped` 是否达到 `max_objects`。如果相等，结果可能被上限截断。

### Top Containers

支持筛选：All Containers、Dict、Table、List、Dict Proxy、List Proxy、Class、Instance。

支持按 Memory、Entries、Load、Incoming References、Outgoing References 排序。每行主要字段包括：

- Address：对象地址，点击后复制地址并跳转到 Addr Search。
- Memory：对象和已分配容器存储的估算字节数。
- Entries/Capacity：有效条目数和当前容量。
- Load：`entries / capacity`。
- References：`in:n / out:n`。
- Business Hint：类型、Incoming 边名、最多 8 个 Key/Value 样本、Value 类型分布和一条最短 Root Path。

Top Containers 用于快速找到大容器、高负载/低负载容器和有明显业务 Key 的异常结构。

### Addr Search

输入对象地址后显示：

- 对象类型、地址、估算字节数和结构摘要。
- 最多 16 条 Key/Value 样本。
- 合并的 `Source | Edge | Target` 引用表。
- 顶部最多三条 Incoming 边摘要；表格内保留完整 Incoming 结果。

含地址的单元格可以点击并继续跳转；左侧返回按钮回到上一个查询地址。

### Refs Search

围绕焦点对象绘制一跳关系：

```text
Incoming --> Focus Object --> Outgoing
```

支持对象类型过滤、按内存/引用数/类型/地址排序和数量限制。卡片颜色用于表达相对字节大小，悬停显示去重后的完整信息。

- 点击卡片：把该对象设为新的焦点，并平滑移动视角。
- `Ctrl + 滚轮`：缩放视图。
- 拖动：平移视图。
- 右键卡片：设为焦点、在 Addr Search 打开或复制地址。
- Copy Address：复制当前焦点地址。
- Addr Search：在地址页打开当前焦点。
- 返回/前进：沿焦点查询历史导航。

### Flame

Flame 是容器持有关系图，不是 CPU 火焰图。构建过程在后台线程运行，未完成时显示加载状态。

生成逻辑：

1. 从 SQLite 读取全部对象、边和 ROOT。
2. 从已知 ROOT 对有向图执行 BFS，为每个对象选择一条最短父路径。
3. 对未从 ROOT 到达的对象，先从零入度节点建立 ORPHAN 分量，再对纯环分量使用兜底根。
4. 只把容器对象加入火焰图路径，非容器对象仍可作为图遍历的中间节点。
5. 按路径聚合容器自身估算字节数，块宽表示该路径下累计字节数。

图中 `ORPHAN` 不等于已经证明的内存泄漏。它表示当前导出的 ROOT 和 EDGE 无法把该子图连接到已知根，可能来自真实孤立结构、未记录的根、边被限制、代理内容未扫描或对象解析失败。

- 左键容器块：以该块为新的火焰图根节点继续下钻。
- 右键容器块：复制地址。
- 滚轮：缩放。
- 拖动：平移。
- Reset：恢复初始视角。

## 常见排查场景

### 超大 Lua 容器

1. 在 Top Containers 选择 All Containers 或具体类型。
2. Sort 选择 Memory。
3. 查看 Business Hint 中的 Key/Value、Value 类型和 Root Path。
4. 点击地址进入 Addr Search，确认一跳上下游。
5. 在 Refs Search 中沿 Incoming 向业务根回溯，沿 Outgoing 查看大对象组成。

### 容量异常或负载异常

- 高 Load 接近 100%：容器接近容量边界，可能即将扩容，但 Core 快照不能证明扩容发生时间。
- 低 Load 且 Memory 很大：可能存在大容量空槽、曾经增长后未收缩或容量策略不合理。
- 结合 Entries/Capacity、Memory 和业务 Key 判断，不要只看单一百分比。

### 大量重复业务结构

1. 在 Types 中确认某类对象数量是否异常。
2. 在 Top Containers 切换到对应容器类型。
3. 比较多个对象的 Incoming 边、Key/Value 样本和 Value 类型分布。
4. 如果结构高度相似且由同一业务边持有，优先检查缓存、对象池或重复注册逻辑。

### 业务 Key 对应异常对象

string Key 不作为目标边写入，但仍作为容器边标签和样本内容保留。可在 Addr Search/Refs Search 中从可疑容器查看完整标签，再点击对应非 string Value 地址继续追踪。

### ORPHAN 子图

先检查分析参数是否截断关系：

```text
edge_limit = 0
min_scan_bytes = 0   # 需要代理容器完整关系时
objects_dumped < max_objects
```

再检查日志中是否有 `parse_error`、GC 链环或 Binary/Core 不匹配。只有在关系数据完整后，ORPHAN 才更接近真实的“无法从当前已知 Lua 根到达”。

## 构建

### Qt Creator

1. 用 Qt Creator 打开 `CMakeLists.txt`。
2. 选择带 Qt Widgets/Qt SQL 的 Desktop MinGW 64-bit Kit。
3. 选择 Release 配置。
4. 执行 Build Project。

### 命令行

在已配置 Qt/CMake 环境的 PowerShell 中：

```powershell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

构建后 CMake 会把 `gdb/raw_dump.py` 复制到可执行文件旁的 `gdb` 目录。

### Windows 独立发布包

使用对应 Qt 工具链的 `windeployqt` 收集 Qt DLL 和插件：

```powershell
windeployqt path\to\raw_view.exe
```

最终发布目录至少应包含：

```text
raw_view.exe
gdb/raw_dump.py
Qt6Core.dll / Qt6Gui.dll / Qt6Widgets.dll / Qt6Sql.dll
platforms/qwindows.dll
sqldrivers/qsqlite.dll
MinGW runtime DLLs
```

将整个目录压缩后上传到 GitHub Release，不要只发布单个 EXE。

## 常见问题

### `No such file or directory`

- Windows 路径会自动转换为 `/mnt/<drive>/...`。
- WSL 原生路径应直接填写 `/home/...`，不要填写 `C:\...` 风格。
- 确认当前 WSL 发行版能看到 Binary、Core、输出目录和 `gdb/raw_dump.py`。

### `No symbol table is loaded`

GDB 没有成功加载匹配 Binary，或 Binary 已剥离且没有调试文件。先在 WSL 中手工验证：

```bash
gdb -q /path/to/binary /path/to/core
```

### `auto could not locate a valid lua_State`

自动候选在目标程序中不存在，或调试信息不足。使用 GDB 手工确认 `lua_State` 地址，然后填入顶部输入框。

### `exec file is newer than core file`

这是 Binary 与 Core 可能不匹配的强提示。即使 GDB 能打开，也可能因结构偏移不同而得到错误结果，应换成生成 Core 时的准确 Binary。

### 共享库和 `libthread_db` 警告

如果 Lua 类型和对象仍能正常解析，这些警告不一定阻止堆分析；但调用栈和部分符号可能不完整。必要时在 WSL 中配置 `set sysroot`、`set solib-search-path` 或对应调试库。

### 分析越来越慢、TSV 很大

- GDB Python 逐对象解析本身开销较高。
- 大容器会产生大量边和 Value 类型计数。
- `edge_limit=0` 追求完整关系，数据规模最大。
- 可适当提高 `min_scan_bytes`、设置 `edge_limit` 或降低 `max_objects`，但必须接受引用图被截断。

### Stop 后没有立即结束

Stop 会终止当前 GDB 子进程或中止 SQLite 导入。操作系统和文件系统清理可能需要短暂时间；如果 GDB 正在处理一次不可中断的 Core 读取，界面反馈也可能延后。

## 准确性说明

- Memory 是基于 Lua 对象结构和容器分配信息的估算值，不等同于进程 RSS 或分配器精确 usable size。
- Core 是单时刻快照，只能说明“当时持有什么”，不能说明“何时创建、增长了多少次”。
- 引用方向为 `from_addr -> to_addr`；Incoming 表示谁持有当前对象，Outgoing 表示当前对象持有什么。
- 一个对象可能有多条父路径；Flame 为形成树结构只选择一条 BFS 最短路径，因此它是路径聚合视图，不是无损的完整有向图。
- 对象解析依赖目标 Lua 分支的数据结构和 DWARF 类型。布局不兼容时必须修改 `gdb/raw_dump.py`。

## 项目结构

```text
raw_view/
|-- CMakeLists.txt
|-- README.md
|-- gdb/
|   `-- raw_dump.py
`-- src/
    |-- main.cpp
    |-- main_window.h/.cpp
    |-- analysis_worker.h/.cpp
    |-- tsv_store.h/.cpp
    |-- flame_view.h/.cpp
    `-- drop_line_edit.h/.cpp
```

| 文件 | 作用 |
|---|---|
| `gdb/raw_dump.py` | GDB 命令、Lua 对象解析、采样、类型分布、ROOT/EDGE/TSV 导出。 |
| `src/analysis_worker.*` | 后台执行 WSL/GDB、进度心跳、取消、TSV 到 SQLite 流程。 |
| `src/tsv_store.*` | SQLite 建表、TSV 流式导入、类型聚合和索引。 |
| `src/main_window.*` | 主界面、Top/Addr/Refs 查询、导航与日志。 |
| `src/flame_view.*` | 容器关系图构建、BFS/ORPHAN 处理、渲染、缩放和交互。 |
| `src/drop_line_edit.*` | 支持拖入 Binary、Core 和输出目录的输入框。 |

## 数据安全

Core、TSV 和 SQLite 可能暴露：

- 业务字符串和配置内容。
- 内存地址与对象结构。
- 账号标识、路径、脚本名或运行参数。

分析文件应保存在受控目录，分享前进行脱敏。GitHub 仓库只应提交源码和无敏感信息的文档，不应提交 Core、TSV、SQLite 或调试日志。

## Release 校验

`v0.1.0` Windows ZIP：

```text
SHA-256: eccaf7c7a3541cbd9b3ae4bba16aa4d152eab7e222aa5feaaafe5ad650f975db
```

上述内容由AI总结
