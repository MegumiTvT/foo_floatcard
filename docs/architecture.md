# 架构与实现说明

这份文档写给以后要改这个组件的人（包括未来的自己）。它记录的是**已经验证过的事实**，不是设计意图。

## 1. 线程模型

foobar2000 的组件是进程内 DLL，播放状态、封面、配置都归宿主主线程所有。卡片的窗口和 Direct2D 设备必须在一个**独立 UI 线程**上，原因是实测：宿主主窗口最小化时，会把它同线程创建的顶层窗口一起变成图标窗口（`IsIconic` = true），甚至 `SW_HIDE` 也会连带隐藏。把窗口放到自己的线程后，宿主最小化对卡片没有影响。

```
宿主主线程                       卡片 UI 线程
----------------------------     ----------------------------
play_callback / album_art        消息循环 + SetTimer(16ms)
  -> 写 PlaybackSnapshot 快照      -> 读快照 -> 组 CardVisual
cfg_var（位置/大小/设置）            -> Direct2D 绘制 -> Present
                                
fb2k::inMainThread(...) <---------- 按钮点击 / 进度条跳转
```

- 快照结构 `PlaybackSnapshot` 由一把 `INIT_ONCE` 初始化的临界区保护；`play_callback` 可能在 `bridge_init` 之前被调用，所以锁必须惰性初始化，不能依赖静态构造顺序。
- 播放位置每 250 ms 由主线程上的 `main_thread_callback` 采样一次（`playback_get_position()`），不在 UI 线程直接调 SDK。
- 所有会改动播放器的操作（播放暂停、上/下一首、跳转、写配置）都通过 `fb2k::inMainThread` 回主线程执行。
- UI 线程只做「取快照 → 画」，不回读宿主状态，这样即使宿主短暂卡住，卡片也只是画面停住，不会死锁。

## 2. 渲染管线

Direct3D 11 + DXGI flip-model 交换链（`DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL`、`DXGI_ALPHA_MODE_PREMULTIPLIED`）+ DirectComposition + Direct2D/DirectWrite。

窗口带 `WS_EX_NOREDIRECTIONBITMAP`，画面只经 DComp 视觉树呈现：

```
D3D11 设备 -> DXGI 交换链(预乘 alpha) -> DComposition Visual -> 窗口
                     |
                D2D 设备上下文
```

每帧画两趟：

1. 把玻璃、封面、文字、进度条、按钮画到一张离屏 `content` 位图（带 `D2D1_BITMAP_OPTIONS_TARGET`，可再作为源）；
2. 把 `content` 用 `DrawBitmap(..., opacity)` + `PushLayer(opacity)` 合成到交换链后缓冲，`Present(1, 0)`。

两趟的好处是「鼠标移出后整体淡出」只需要改一个不透明度，不必重画内容；同时 `D2DERR_RECREATE_TARGET` 时重建目标位图的逻辑只集中在一处。

### 玻璃分层（自下而上）

1. 强调色径向辉光（从封面取色）
2. 强调色底部色雾
3. 白色顶部高光渐变
4. −22° 旋转的镜面扫光带（随时间缓慢移动）
5. 底部内阴影
6. 1.1 px 外描边高光

所有图层都被裁剪在同一个圆角矩形里，圆角半径 = `8 DIP × 96 / 实际 DPI`，与 DWM 的窗口圆角一致（见下节），所以玻璃外缘不会露出亚克力底。

## 3. 亚克力与圆角

- 背景模糊：`SetWindowCompositionAttribute` + `WCA_ACCENT_POLICY=19`，`AccentState = ACCENT_ENABLE_ACRYLICBLURBEHIND (4)`，`GradientColor` 为 `0xAABBGGRR` 形式的深色 + alpha。tint 会朝封面强调色混 16 %，让玻璃带一点封面色。
  - 这是未文档化 API，首次使用前用 `GetProcAddress` 检测；不可用时回退为近不透明底色。
  - **`SetWindowRgn` 对这个组合完全无效**（实测：既裁不掉亚克力的矩形底，还会让 DComp 内容整块消失），不要再用。
- 圆角：窗口样式是 `WS_POPUP | WS_CAPTION`，但通过
  - `WM_NCCALCSIZE` 里 `p->rgrc[0] = p->rgrc[1]` 抹掉非客户区（否则会出现 8 px 深色边框和 31 px 标题栏），
  - `DwmSetWindowAttribute(DWMWA_NCRENDERING_POLICY, DWMNCRP_DISABLED)` 关掉边框绘制，
  - `DwmSetWindowAttribute(DWMWA_BORDER_COLOR, DWMWA_COLOR_NONE)` 去掉 1 px 描边，
  - `DwmSetWindowAttribute(DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_ROUND)`

  得到由 DWM 裁切的 8 px 圆角。DWM 只给 8 px（或小圆角 4 px），不接受自定义半径，所以绘制端必须对齐这 8 px。

## 4. 封面与取色

- `album_art_manager_v2::get()->open(handle, {cover_front}, noAbort)` 取原始字节，WIC 解码，超过 512 px 用 Fant 缩放，统一转成 `32bppPBGRA`（预乘 BGRA，可直接喂 D2D）。
- 取色 `palette_vibrant()`：64×64 抽样 → 反预乘 → 转 HSL → 按 `饱和度² × 中间亮度权重` 累计到 24 个色相桶 → 取权重最大桶的均值 → 饱和度和明度夹到适合 UI 的区间；没有可用颜色时回退中性蓝灰。
- 封面切换使用双槽交叉淡入（`promote_cover()` 交换槽位，`cover_alpha` 从 0 升到 1，约 260 ms）。
- 曲目没有封面时必须**显式清空两个槽**，否则会继续显示上一首的封面（已修复的 bug）。

## 4.5 歌词

- 数据来源（foobar2000 SDK 没有歌词服务）：同目录 `<同名>.lrc`，其次内嵌标签 `UNSYNCEDLYRICS` / `LYRICS` / `LYRIC`。主线程在切歌时用 `filesystem::g_get_native_path()` 把 `file://` URL 转成本地路径，再用 `file_info::meta_get_count_by_name()` / `meta_get()` 取标签。
- 解析（`src/lyrics.cpp`）：`[offset:]`、`[mm:ss.xx]`、一行多时间戳；行内 `<mm:ss.xx>` 增强时间戳切成 `LyricWord` 列表；同时间戳的两行合并为「原文 + 译文」，时间行后紧跟的无时间戳行也作为译文。
- 逐字进度 `line_progress()`：有 `words` 时按每个片段的起止时间累计已唱字符数；没有时用「本行到下一条歌词」的区间按字符比例线性推进。
- 绘制：同一行画两次——整行 40 % 白的底色，再用 `PushAxisAlignedClip` 裁到「已唱宽度」重画一次满亮度；宽度用独立 `IDWriteTextLayout`（4096 px 宽、不换行）的 `widthIncludingTrailingWhitespace` 量出，超长行按可用宽度裁。
- 版面：四个控件共享 compute_card_button_row()；命中区和进度条热区保持垂直隔离，窄卡片时自动收紧横向间距。歌词区从歌手行下方延伸到控制行上方。
- 字体按尺寸缓存：`fLyric` / `fLyric2` 记录当前字号，尺寸变化超过 0.25 px 才重建 `IDWriteTextFormat`；`LineCache lyricCache[4]` 缓存 4 行（当前行/译文、上一行/译文）的 layout 与自然宽度，文本不变就不重建。
- 平滑时钟：宿主每 250 ms（现在 120 ms）才报一次位置，若直接用它驱动扫光和换行，就会出现「每秒跳四下」的卡顿感。`src/card_core.cpp` 用一次 `QueryPerformanceCounter` 采样做外推：`sync_clock()` 在 stamp/播放状态变化或偏差过大时重置基准，`smooth_position()` 返回 `base + (now - baseTime)` 并夹到 `[0, length]`；纠偏是**非对称**的——落后超过 20 ms 立刻追上，超前要超过 300 ms（真实跳转/换曲）才回拉，避免把「采样本来就旧」误判成跳变。
- 点卡片上的暂停要**当场冻结**：暂停命令要过主线程才真正生效，位置采样也最多旧一个轮询周期，若继续外推，扫光会在点击后多爬几个字。`run_button(1)` 在发出命令前就调 `freeze_clock()`，而且**锚点用的是「上一帧真正画出去的位置」（`g_last_drawn`），不是点击瞬间重新外推的值**——重绘是有滞后或跳帧的，用外推值当锚点会让画面在点击后先往前跳一小段再停住，那正是「多走几个字」的来源。`sync_clock()` 在冻结期间一旦看到 `playing=false` 就确认「暂停已落地」并保持该位置（不回跳到更旧的采样值），超过 500 ms 还没落地则放弃冻结、回到真实采样；点播放时 `resume_clock()` 立刻恢复外推，不用等下一个采样。另外，宿主侧发起的暂停（媒体键、播放器自己的按钮）也会在 `sync_clock()` 里被识别，锚点取 `max(上一帧位置, 宿主采样)`，既不会倒退也不会往前跳。
- **暂停后宿主的播放位置仍在往上走**（实测：暂停瞬间 267.70，随后 267.76 → 268.31 → 268.94，是输出缓冲还在排空）。早期版本在 `sync_clock()` 里按「本地钟领先宿主 0.3 s 就重同步」的规则，暂停后这段虚高的读数把时钟一次次往前拉，扫光就会继续走字——这才是反复出现的根因，前面两版只处理了「冻结」和「锚点」，没处理暂停样本本身在动。现在 `sync_clock()` 在 `running == false` 时**只允许 stamp 变化（换曲 / seek）改写位置**，其余一律保持冻结值，宿主读数再怎么飘也不跟。宿主侧发起的暂停（媒体键、播放器自己的按钮）在进入暂停状态的那一次采样上锚定到 `max(上一帧位置, 宿主采样)`，之后同样不再跟随。

## 4.6 NeoESLyric 与输出设备联动

- src/neo_lyric_guids.h 保存 NeoESLyric 的四个固定 GUID：桌面歌词状态、确保进入全屏、确保打开桌面歌词并启用罗马音、确保关闭桌面歌词。菜单名称不参与查找。
- src/neo_lyric_bridge.cpp 只在 fb2k::inMainThread 回调内枚举 mainmenu_commands、读取 flag_checked 和执行 GUID。播放前读取桌面歌词状态并调用 ensure-open；卡片只拥有「播放前关闭、调用后已打开」的窗口，暂停只为该窗口执行 ensure-closed。缺少 NeoESLyric 时联动安静跳过，播放命令继续执行。
- 封面静止点击调用 ensure-fullscreen GUID。这个命令是幂等的；拖动阈值仍约为 6 DIP。
- src/output_switch.cpp 独立使用 output_manager_v2 枚举设备、构建原生 radio 菜单、执行 setCoreConfigDevice() 并回读确认。设备操作经 fb2k::inMainThread 调度；菜单锚定在耳机按钮处向上弹出，不更改 Windows 默认设备，也不依赖 NeoESLyric。
## 4.7 边缘收纳

没有曲目在播放时，卡片会滑进屏幕边缘，只留一张淡化的封面：

- **判定**：`dock_logic()` 每 120 ms 跑一次，`wants_dock = !has_track || !playing || paused`。停止、列表放完、暂停都算「没有在放音乐」；一旦真正在播放（`playing && !paused`）或鼠标在卡片上，立即 `dock_expand()`，并把 `g_dock_ready_at` 和 `g_last_mouse` 一起往后推，所以刚展开的卡片不会立刻又被收回去（滑入过程中也不开始计时）。
- **几何**：`dock_measure()` 用 `g_rest_rect`（展开态窗口矩形）+ `MonitorFromRect` 所在显示器的 `rcWork` 算贴边位置。可见条带 = 封面宽 + 16 DIP 发光余量；内容同时反向平移（右贴边 `offset = margin - cover_x`，左贴边 `offset = w - cover_size - margin - cover_x`），所以停稳时露出来的正好是封面本身，而不是封面前面那段内边距。
- **动画**：只有 `DS_SLIDE_OUT / DS_SLIDE_IN` 两个状态，520 ms，缓动 `ease5(t) = t³(t(6t-15)+10)`，每帧 `SetWindowPos(SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)` 加内容位移。**体积透明度与位移同曲线同步**：`v.body_alpha = 1 - smoothstep(clamp(g_dock_t))`（`dock_fade()`），两端导数为零，所以起步和收尾都不会「啪」一下；早先试过的两种做法都失败——严格绑五次曲线的淡化会让卡片几乎到最后几帧才现身，先淡完再滑则看起来像闪断。
- **发呆变暗与收纳的接力**：`tick_interaction()` 的不透明度缓动改成按时间常数（`k = 1 - exp(-dt/0.16)`，约半秒），并且卡片滑出后 `g_hold_lit_until` 保持满亮度 1.8 s，避免「刚亮起来就掉到 30 %」那种突兀。
- **发光**：`Renderer::draw_dock_glow()` 在封面圆角矩形外画一圈深色贴合边 + 6 圈随距离衰减的强调色描边（`mix(accent, white, 0.45)`），只在 `v.dock_glow = dock_ease(g_dock_t) > 0` 时出现；用描边堆叠是为了不引入 D2D 效果图，成本只有几个 `DrawRoundedRectangle`。
- **不透明度**：播放中或刚展开后 `g_opacity` 恒为 1；没有播放且还没滑走时按设置降到「淡出后的不透明度」。`effective_opacity()` 在 `g_opacity` 与 1.0 之间按 `dock_ease` 插值，**收纳过程中封面因此被平滑抬到正常不透明度**，贴边后封面保持清晰、不再额外变暗（`v.dock_dim` 保留但恒为 1）。
- **玻璃去哪了**：`draw_scene()` 用 `v.body_alpha` 把玻璃、文字、控件分别包进不透明度层，封面与发光留在层外；`apply_backdrop()` 只在 `body_alpha > 0.02` 时开亚克力——否则亚克力会覆盖整个窗口，贴边时在封面四周露出一块灰色玻璃板（用户实际指出的问题）。
- **窗口存在性**：收纳只改窗口位置，`WM_NCHITTEST` 在收纳态一律返回 `HTCLIENT`，所以封面可以悬停（`WM_MOUSEMOVE` 命中即 `dock_expand()`）、可以点击展开；watchdog 的期望可见性不受影响，不会被弹回。
- **持久化/显示器**：`WM_SIZE` 会让 `dock_measure()` 重算（改尺寸后依然只露封面），`g_rest_rect` 在 `WM_EXITSIZEMOVE` 更新；换显示器时按新工作区重新计算。
## 5. 交互与动画

- 命中测试全部在 UI 线程用布局矩形算；compute_layout() 输出同一组四按钮中心供绘制和命中使用，按钮命中半径为 button_r + 9 DIP。
- 拖动/缩放交给系统：`WM_NCHITTEST` 返回边缘/角落的 `HT*`，主体返回 `HTCAPTION` 后由 `WM_NCLBUTTONDOWN` 触发原生移动。
  - **坑**：`SendMessage(WM_NCLBUTTONDOWN, HTCAPTION, 0)` 的 lParam 必须传当前光标的屏幕坐标（`MAKELPARAM(pt.x, pt.y)`），传 0 会让窗口以左上角为抓取点、瞬间跳到光标下再滑行。
- 淡出/淡入用指数缓动（每 16 ms 向目标靠近 14 %），目标不透明度来自设置。
- 文字切换用 `text_t` 在两套字符串之间交叉淡入淡出；只有播放事件的 `stamp` 变化才切换，所以快速切歌不会出现旧信息盖住新信息。

## 6. 稳定性措施

- **watchdog**（400 ms）：比对该窗口的可见性/最小化状态与期望值，不一致就纠正——这正是「宿主被最小化后卡片依旧显示」的保底手段；直接发 `WM_FC_CMD` 隐藏时也会同步期望值，避免被 watchdog 弹回来。
- `D2DERR_RECREATE_TARGET`、设备丢失、swapchain resize 都有重建路径。
- 封面解码失败、封面为空、`metadb_handle` 无效、播放器停止都走占位分支，不会留下上一首的残留。
- 日志写到 `<profile>\floatcard.log`（每次启动覆盖），排查问题只看这一个文件；正式用户可以忽略它。
- **离屏自愈**：`sanitize()` 会用 `EnumDisplayMonitors` 检查保存的位置是否有至少三分之一落在某个工作区里，没有就回到默认位置（右下角）；`WM_DISPLAYCHANGE` 时若窗口已经跑到不存在的显示器上也同样回位——第二块屏拔掉后卡片不会永久卡在屏幕外。

## 7. 重新生成 SDK 静态库

SDK 只提供源码，`build\lib\` 里的三个库需要用 MSBuild 现编（本机 VS2026，PlatformToolset v145，Win SDK 10.0.26100）：

```powershell
msbuild refs\sdk\sdk\pfc\pfc.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /p:WindowsTargetPlatformVersion=10.0.26100.0
msbuild refs\sdk\sdk\SDK\foobar2000_SDK.vcxproj /p:Configuration=Release /p:Platform=x64 ...
msbuild refs\sdk\sdk\foobar2000_component_client\foobar2000_component_client.vcxproj /p:Configuration=Release /p:Platform=x64 ...
```

编完把生成的 `.lib` 复制到 `build\lib\`。`libPPUI`、`foobar2000_sdk_helpers` 依赖 WTL（`atlapp.h`），本机没有，本组件也不使用。

## 8. SDK 使用要点（踩过的坑）

- `core_api::get_profile_path()`、`metadb_handle::get_path()` 返回的是 `file://` URL，写文件前必须 `filesystem::g_get_native_path()` 转换，否则 `CreateFileW` 报 123。
- `play_callback` 的 10 个方法全是纯虚，漏实现会得到「无法实例化抽象类」的编译错误。
- `player_callback`、播放控制、`cfg_var` 写入都只在主线程安全。
- `cfg_var_modern` 的 key 形如 `cfg_var.<大写GUID>`，存在 `profile\config.sqlite`，卸载组件不会自动清理。
- 组件 DLL 只导出 `foobar2000_get_interface`（由 `foobar2000_component_client.lib` 提供），不要自己写导出表。
- 只有 `user-components-x64\<组件名>\*.dll` 会被加载，其他文件会被忽略。