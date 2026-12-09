# 第一阶段调研报告：原版 Playlist View 上的「切歌/悬停抬起动画」

调研日期：2026-10-22（Asia/Shanghai）
目标版本：foobar2000 v2.25.10.0（portable，`D:\foobar2000`）
本次只做只读调研与最小验证，未修改你的任何配置。

---

## 0. 一句话结论

**「切歌触发」能可靠做到；「行+封面一起抬起/回弹」「悬停抬起」这两项的渲染，官方接口一律不提供，原版 Playlist View 是闭源组件且没有任何绘制/命中测试扩展点。**
在不替换原版播放列表视图的前提下，唯一可行路线是**在它之上做外挂绘制**（子类化窗口注入绘制，或置顶覆盖层），这属于非官方做法，需要你确认是否接受。

---

## 1. foobox 源码分析结果

`@D:\Dol\foobox-cn-master.zip` 解压后（`refs\foobox-cn-master`）**不是 C++ 源码**，而是一套 DUI 皮肤配置 + JavaScript：

- 皮肤由 Default UI 布局（`theme.fth`）+ **JSplitter**（Spider Monkey Panel 分支）+ `openhacks_mod` + ESLyric 组成。
- 播放列表不是原版组件，是 JS 面板自己画的：`script\js_panels\jsplaylist.js`（87 KB）、`script\js_panels\jsplaylist\WSHplaylist.js`（83 KB）、`WSHheaderbar.js`、`WSHscrollbar.js`、`base.js`；封面面板是 `script\js_panels\infoArt.js`。
- 已确认其中确实有动画相关设施：`repaint_rate: 20`（约 50 fps 定时器）、`window.SetInterval` 主循环、每次 tick 调 `window.Repaint()`、可选 `full_repaint()/cover_repaint()` 双缓冲、封面走 `profile\foobox\covercache\cache.db` 缓存 + `utils.GetAlbumArtAsyncV2`、行高 `cRow.settings_h * zdpi`。

**要点**：JS 面板"能"做行/封面的抬升动画，代价是整个面板 `Repaint()`；这正是 JS 方案在大列表下卡顿的原因，也是它无法替代原版视图的原因。foobox 的这套代码对我们**只是参考（动画时序、缓动、双击/单击判定）**，不能直接复用到原版视图上。

---

## 2. 官方接口依据（全部来自已下载的官方 SDK 2026-10-01，`refs\sdk\sdk`）

已确认存在的接口：

| 接口 | 头文件 | 能做什么 | 不能做什么 |
|---|---|---|---|
| `play_callback::on_playback_new_track(metadb_handle_ptr)` | `play_callback.h` | 任何来源切歌（自动下一首、快捷键、按钮、点歌、跳转）都会回调；主线程 | 不提供"行在哪" |
| `playlist_manager::get_playing_item_location(t_size*, t_size*)` | `playlist.h` | 拿到当前播放项所在的播放列表与序号 | 不提供可见行号/行矩形 |
| `playlist_callback`（`on_items_*`、`on_selection_changed`、`on_playlist_switch`…） | `playlist.h` | 列表内容/选中变化 | **没有滚动通知** |
| `ui_element` / `ui_element_config` / `ui_element_instance` | `ui_element.h` | 写自己的 DUI 元素 | **无法枚举已存在的元素实例**，也没有办法拿到原版 Playlist View 的对象/HWND |
| `ui_element_host_manager::highlight_element(HWND)` | `ui_element.h` | 闪烁某个元素 | 只能整个元素，不能到行 |
| `album_art_manager_v2` | `album_art.h` | 取封面数据 | 不提供封面绘制位置 |
| `libPPUI`（SDK 自带**完整源码**） | `libPPUI\CListControl.h:44` 等 | 原版播放列表用的就是它的窗口类：`GetWndClassName()` 返回 `L"libPPUI:CListControl"` | 实例在 `foo_ui_std.dll` 内部，插件无法把实例指针拿到手 |

**关键否证**：在整个 SDK 树里搜索 `playlist_view`，**0 处命中**（`foobar2000\SDK\*.h` 与全目录均无）。也就是说 v2 SDK **没有**任何"播放列表视图"接口：不能查询、不能注入、不能替换其行为。原版 Playlist View 的实现位于闭源的 `foo_ui_std.dll`。

另外 `libPPUI` 源码里 `CListAccessible.cpp` 实现了 MSAA（`get_accChildCount` / `accLocation` / `ROLE_SYSTEM_LIST`），这给了我们**唯一一条正规的来源**去读行矩形——见第 5 节实测。

---

## 3. 实测：原版 Playlist View 的窗口结构与可观测数据

在**独立测试实例**（`test-fb2k\`，从 `D:\foobar2000` 复制的 exe + 组件 + 运行时，独立 profile）里跑默认 DUI 布局，实测：

```
主窗口          cls={97E27FAA-C0B3-4b8e-A693-ED7881E99FC1}   "foobar2000 v2.25.10"
└ DUI 宿主      cls={B73733CA-9B0A-4f53-93FA-AC95D4FF2166}   name='Cthulhu fhtagn!'
  └ 分割器      cls={57D1E69F-24BD-44f3-A1E4-6F542626C513}
    ├ #32770 → 封面元素   cls={36DB42AB-7993-4620-9322-6CA4207D0640}
    ├ #32770 → 另一元素   cls={03B6060F-3707-4dc7-B94A-51B7AEC71343}
    └ #32770 → 播放列表   cls=libPPUI:CListControl   （810x647，内含 SysHeader32 列头）
```

三点重要事实：

1. **播放列表视图本身就是一个 `libPPUI:CListControl` 窗口**（不是"里面还有个子窗口"），整块绘制由它自己完成。
2. **封面是另一个独立窗口**（另一个元素、另一个 `#32770` 宿主）。"行和封面一起抬"意味着**跨窗口同步动画**，不是同一个绘制表面。
3. 工具栏是 `ATL:ReBarWindow32`，状态栏 `ATL:msctls_statusbar32`，与动画无关。

### MSAA 实测（行矩形与内容可读）

对播放列表窗口做 `AccessibleObjectFromWindow(OBJID_CLIENT, IID_IAccessible)`，一个 4 首歌的列表返回 9 个子节点：

```
#1..#4  role=34 (LISTITEM)  name='? - ?  01 Test A 0:03'  loc=(x,127,560x21)  state=0x1200002
#5      role=9             name='Columns Header'          loc=(x,102,808x24)
#6..#9  role=20 (GROUPING) 0x0 矩形（分组容器占位，state 含 INVISIBLE|OFFSCREEN）
```

- 行矩形精确到像素，行高 21 px，`name` 是整行文本。
- 播放状态下焦点行 `state` 变为 `0x1300006`（含 FOCUSED|SELECTED）。
- 换成一个只有 1 首歌的播放列表时，子节点变为 3 个——**MSAA 反映的是当前活动列表的可见行**。
- 单次 `accLocation` 跨进程开销 **0.192 ms**（150 次 / 28.8 ms），20 行约 4 ms，可以按需调用而不是每帧调用。

### 悬停反馈实测

把鼠标移到第 2 行上（`SetCursorPos` 到行内），再 `PrintWindow` 该控件，与"鼠标在窗口外"的截图逐像素比对：

> **差异像素 = 0。原版播放列表视图对悬停没有任何视觉反馈。**

也就是说：悬停效果必须我们自己画；好消息是不会和原生 hover 绘制打架，坏消息是"悬停行"完全要靠我们**自己算**（光标坐标 + 行矩形）。

### 抓帧能力实测

`PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)` 对主窗口和该控件都成功（截图见 `verify\dui-default-pw.png`、`verify\ctrl-list.png`），810x647 区域 **16.5 ms/帧**。结论：**逐帧实时截屏不可行**，只能"动画开始时截一帧，动画过程中重绘缓存的位图"。

---

## 4. 技术障碍（按严重程度）

1. **没有绘制扩展点**（致命）。原版视图的行是 `libPPUI::CListControl` 的 `RenderItem` / `RenderGroupHeader2` / `RenderOverlay2` 虚函数画的，实例派生类在 `foo_ui_std.dll` 里，插件拿不到实例，也没有任何"让我参与这一行绘制"的钩子。要让行"抬起 6~8 px"，只能把像素搬走——即外挂绘制。
2. **"抬起"必须先遮住原行**。否则会出现"原行还在 + 复制体浮起来"的双影。遮住原行 = 往原控件表面覆盖绘制，这只能通过子类化或覆盖窗实现。
3. **跨窗口同步**（封面）。播放列表与封面是两个独立窗口，要"相对位置不变地一起抬"，两个窗口的重绘必须同帧，这只能在同一个绘制周期内完成（即两条绘制路径都要被我们接住）。
4. **滚动没有通知**。`playlist_callback` 不提供滚动事件。若用 MSAA 取行矩形，滚动后缓存会过期；必须自己接 `WM_VSCROLL`/`WM_MOUSEWHEEL`（子类化可得）或定时校验。
5. **分支状态多**：分组头（role=20 的容器）、列宽变化、行高设置、主题切换、高 DPI 缩放、自动滚动到播放项、双击进入编辑、拖放排序——每一个都会让"缓存的截图"失效。
6. **性能红线**：要求"不卡顿"。实时截屏 16.5 ms/帧不可接受；只能用"截一帧 + 重绘位图"，且绘制区域严格限制在动画行/封面矩形内。

---

## 5. 方案比较

| 方案 | 保留原版视图 | 动画质量上限 | 交互破坏风险 | 工作量 | 结论 |
|---|---|---|---|---|---|
| **A. 置顶覆盖层**（独立 layered 窗口，截图+补间） | 是 | 中：受窗口层级、DPI、滚动同步影响，可能 1 帧错位 | 中：需精确 `WS_EX_TRANSPARENT` + 不抢焦点 | 中 | 可行但边缘情况多 |
| **B. 进程内子类化注入绘制**（接管 `libPPUI:CListControl` 的 `WM_PAINT`，原绘制后合并我们的行位移） | 是 | 高：与原生同一绘制周期，无层级/无竞态 | 中：依赖控件内部细节，崩溃会影响整个播放器 | 中高 | **推荐先做原型验证** |
| **C. 自建 DUI 元素替代播放列表**（用 SDK 自带 `libPPUI` 重写视图） | 否 | 最高：完全掌控 | 低（自己写的），但"不是原版" | 大（列/分组/拖放/编辑/自播放列表/菜单/键盘/自动滚动全要重做） | 与你的硬约束冲突 |
| **D. 继续用 foobox / JSplitter 面板** | 否 | 中：JS 50fps 定时器，整面板重绘 | 低 | 小 | 你已经否决过（卡顿、非原版） |

补充：

- **封面**部分可以"局部自治"：封面面板不是交互密集控件，把它换成我们自己的 DUI 元素（或由覆盖层负责）不会破坏播放列表的任何交互。这能显著降低 ③ 的复杂度。
- 方案 B 中"行几何"用 **MSAA（`libPPUI` 自带的可访问性实现）**，而不是逆推滚动位置和行高——这是唯一有源码依据的读法。
- 悬停行判定：光标坐标 + 行矩形 + `WM_MOUSEMOVE` 子类化；"光标不动但列表滚动"用 `WM_VSCROLL`/`WM_MOUSEWHEEL` 补偿。

---

## 6. 最小验证结果

**已验证（有实测证据）**

- 独立测试实例能正常启动并跑默认 DUI 布局（截图 `verify\dui-default-pw.png`、`verify\dui-with-tracks.png`）。
- 播放列表窗口类 = `libPPUI:CListControl`，封面 = 独立窗口 `{36DB42AB-…}`，二者不同窗口。
- MSAA 可取到：行矩形（560x21）、行文本、role、state（选中/焦点），以及列头与分组节点。
- 跨进程 `accLocation` 0.192 ms/次；`PrintWindow` 810x647 16.5 ms/帧。
- 原版视图**无悬停视觉反馈**（逐像素比对差异 = 0）。
- SDK 无 `playlist_view` 接口（全树 0 命中）；`ui_element.h` 无法枚举活动元素实例。
- 切歌通知接口 `play_callback::on_playback_new_track` 存在且为非实验性公开接口。

**未验证（需要下一阶段原型才能回答）**

- 方案 B 的绘制注入在**滚动 / 主题切换 / 高 DPI / 双击编辑 / 拖放**同时发生时的稳定性。
- 动画本身是否达到"无闪烁、无重影、60fps 位移"的观感（需要原型实测）。
- 原版控件在 `WM_NCPAINT`/双缓冲下"合并绘制"的实际效果（`libPPUI` 有双缓冲开关，具体走哪条路径要试）。
- 你的真实配置里"封面"的位置与尺寸（当前安装是 foobox，不是原版布局）。

**说明**：本阶段没有写任何插件代码，`tools\` 下只有探针脚本（`win_enum.ps1`、`capture_window.ps1`、`capture_ctrl.ps1`、`hover_probe.ps1`、`acc_probe*.exe` 等），全部是只读观测工具。

---

## 7. 后续建议（等你确认后再动手）

建议路线：**先用方案 B 做一个"单行位移"原型**（不含封面、不含悬停），验收标准：

1. 切歌后播放行上移 6 px → 回落 → 2~3 px 回弹 → 归位，总时长 420~480 ms，全程无闪烁/双影；
2. 动画期间点击/双击/滚动列表，无错位残留，动画可被打断并立即复位；
3. 空闲时无定时器空转，CPU 占用可忽略；
4. 卸载插件/重启后，原版视图行为完全恢复。

通过后再逐步加：悬停抬起（含"停留保持/移出恢复"）→ 封面同步抬起（先做"封面替换为自己的元素"）→ 三态协调。

### 需要你决定的问题

1. **目标布局**：你的真实配置现在是 foobox（JSplitter 播放列表），要验证/落地这个效果，需要切到"原版 Playlist View"的 DUI 布局。你是否接受先把布局改成原版视图（或另开一个布局配置）？
2. **封面位置**：你要的"封面"是默认布局左侧那种**独立封面面板**，还是希望封面显示在**播放列表行内**（foobox 那种）？这决定动画是"跨两个窗口"还是"只在一个窗口内"。
3. **是否接受非官方手段**：方案 B 需要接管原版控件的窗口过程（子类化）。它不改你的文件、可随时卸载，但严格说属于未公开接口。接受 / 只接受纯覆盖层 / 都不接受？
4. **验收环境**：目标 DPI（100% / 125% / 150%）与窗口尺寸，原型按哪个调？
5. **可接受的最坏情况**：如果方案 B 在滚动/编辑等场景下无法稳定，我可以退回方案 C（自绘元素，行为对齐原版）吗？还是必须"原版视图 + 动画"两者兼得？

---

## 附：证据与工具位置

- 截图：`verify\dui-default-pw.png`（默认布局）、`verify\dui-with-tracks.png`（有 4 首歌）、`verify\ctrl-list.png`（仅播放列表控件）、`verify\hover-base.png` / `verify\hover-row2.png`（悬停比对，逐像素相同）。
- 窗口枚举输出：`verify\windows.txt`。
- 探针脚本：`tools\win_enum.ps1`、`tools\capture_window.ps1`、`tools\capture_ctrl.ps1`、`tools\hover_probe.ps1`、`tools\acc_probe3.exe` / `acc_probe4.exe`（MSAA 枚举行）、`tools\acc_perf.exe`（耗时测量）。
- 官方 SDK：`refs\sdk\sdk\`（2026-10-01），`libPPUI\CListControl.h`、`libPPUI\CListAccessible.cpp`。
- foobox 源码：`refs\foobox-cn-master\script\js_panels\jsplaylist.js` 等。
- 测试实例：`test-fb2k\`（独立 profile，已关闭；不会影响 `D:\foobar2000`）。