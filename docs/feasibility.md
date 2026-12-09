# foobar2000 桌面悬浮音乐卡片：可行性分析

分析对象：`D:\Dol\BetterLyrics-dev.zip`（BetterLyrics，带歌词卡片功能的开源音乐播放/歌词软件）
目标：**由 foobar2000 加载的原生组件**（`.fb2k-component`），提供独立的液态玻璃风格悬浮音乐卡片窗口。

---

## 一、结论

**可行，按原生 C++ 组件路线实施，无阻塞性技术障碍。**

三个关键判断：

| # | 判断 | 依据 |
| :-- | :-- | :-- |
| 1 | 玻璃/模糊效果可以做到「真实模糊背景」，不是贴图蒙版 | 本机实测：`SetWindowCompositionAttribute(ACCENT_ENABLE_ACRYLICBLURBEHIND)` 在无边框 `WS_POPUP` 窗口上生效，背后桌面内容被真实高斯模糊（截图 `verify\glass-accent.png`） |
| 2 | 独立窗口可以不置顶、可被游戏遮挡；「主窗口最小化后仍显示」需要专门处理 | 宿主会连带最小化/隐藏同一线程上的窗口（实测）；对策是把卡片窗口放到组件自建的 UI 线程并加可见性自愈。这是唯一一条尚未在正式组件上复验的需求 |
| 3 | 参考项目不能直接复用代码，但技术路线与设计语言可迁移 | BetterLyrics 是 C# / WinUI 3 / Win2D（658 个 .cs），许可证 GPLv3；改用原生 C++ 重写，Win32 + Direct2D + DirectComposition 等价能力覆盖其全部所需效果 |

**需要说明的方向调整（不改变交付物，但影响实现方式）**：
参考项目是**独立 EXE 型 WinUI3 应用**，把它的代码「移植」进 foobar2000 组件不成立（运行时、UI 框架、语言都不同）。实际做法是：**提取它的设计规则与算法（模糊策略、封面管线、动画曲线、防竞态手法），用 foobar2000 SDK + 原生 Win32/Direct2D 重新实现**。最终交付仍是用户要求的 `.fb2k-component`，不引入任何独立进程。

---

## 二、参考项目（BetterLyrics）分析要点

完整报告见 `docs\betterlyrics-analysis.md`（含逐条代码位置）。

**架构**：`BetterLyrics.Core` / `.Sdk` / `.WinUI3` 三工程，UI 用 MVVM + WeakReferenceMessenger；歌词由 Win2D 逐帧自绘，不是 XAML 排版。

**窗口管理**（可直接借鉴的 Win32 手法）：
- 单一窗口类 + 形态枚举（壁纸层 / 任务栏 / 桌面浮窗 / 全屏歌词），不是多个窗口类；
- `WS_EX_LAYERED | WS_EX_TRANSPARENT` 做点击穿透与锁定；`SHAppBarMessage` 做 Dock 占位；`Progman 0x052C → WorkerW + SetParent` 做壁纸层；`SetParent` 到 `Shell_TrayWnd` 嵌任务栏；
- 位置/尺寸用结构体持久化，多屏迁移带 3px 容差，监听 `WM_DISPLAYCHANGE` 与显示器热插拔。

**材质**（关键事实）：整个仓库**没有** `SetWindowCompositionAttribute`，也**没有** `DwmSetWindowAttribute` 背景材质调用。它的「模糊」是**自绘**：把封面放大 → 高斯模糊一次 → 缓存成渲染目标 → 每帧只做旋转/位移。设置页用的 `MicaBackdrop` / `DesktopAcrylicBackdrop` 是 WinUI3 封装（图片见 `WindowExtensions.cs:34-46`）。

**音乐信息**：走 Windows 全局媒体会话（GSMTC）。这一层在 foobar2000 组件里**不需要**，宿主 SDK 提供更准确、更及时的数据（见 §六）。

**封面管线**：SMTC 字节 → 搜索服务（本地/SMTC/iTunes/酷狗/Last.fm + 磁盘缓存）→ 异步解码 → 双缓冲交叉淡化。**发现真实缺陷**：UI 侧异步加载没有世代号校验，后完成者胜出，快速切歌时旧图可能覆盖新图——我们的实现必须加 generation 校验。

**动画体系**（最值得迁移）：值过渡关键帧机（含临界阻尼弹簧）、「距离因子 + 指数错峰延迟」、卡拉 OK 的「文字白模 + 4 停渐变 + AlphaMask」。对音乐卡片，主要用其**缓动曲线与过渡编排思想**。

**许可**：GPLv3（README 说 v3.0，SDK 的 csproj 写 `GPL-3.0-or-later`，表述不一致，按 v3-only 保守处理）。算法/公式/数据结构不受版权保护，**逐行翻译代码、复制 XAML 样式、复制其字体资源会触发传染**。因此采用 **clean-room 两段式**：本报告只提取「行为规格」，C++ 侧独立实现；不复制任何代码、样式表或资源；文档中注明「设计参考」。

---

## 三、逐项需求可行性

| 需求 | 实现方式 | 可行性 |
| :-- | :-- | :-- |
| 由 foobar2000 加载 | 原生 DLL 组件，`DECLARE_COMPONENT_VERSION` + `initquit`；打包成 `.fb2k-component`（实测该格式就是普通 ZIP，本机两个组件均为 `50 4B 03 04`） | ✅ 已验证编译 |
| 独立桌面窗口 | 组件内自建 UI 线程 + `WS_POPUP` 无 owner 顶层窗口；不 `SetParent`，不 `WM_CHILD` | ✅ |
| 液态玻璃 / 磨砂模糊 | DComp 逐像素 alpha 交换链 + 亚克力毛玻璃 + 自绘白色玻璃渐变、边缘高光、缓慢移动镜面带；Win11 失败时回退实色玻璃 | ✅ 已实测 |
| 圆角 | 由 Direct2D 内容的 alpha 圆角矩形实现（逐像素透明），不依赖 DWM 圆角 | ✅ 已实测 |
| 实时封面/歌名/歌手/时间/时长 | `now_playing_album_art_notify_manager` + `play_callback` + `titleformat` 取标题/艺术家；封面经 WIC 解码 | ✅ 头文件已核实 |
| 上一首/播放暂停/下一首 | `playback_control::start(track_command_prev/next)`、`pause()`；**必须在主线程调用**（SDK 明确要求），经 `main_thread_callback` 转发 | ✅ |
| 点击进度条跳转 | `playback_control::playback_seek(seconds)`；拖动时本地预览 | ✅ |
| 鼠标移入显示、移出延迟淡化 | 整窗不透明度用 DComp 根视觉 `SetOpacity` 补间；`TrackMouseEvent` 判定离开；延迟与目标不透明度可配置 | ✅ |
| 切歌淡入淡出、快速切歌不乱序 | 双图层交叉淡化 + **generation 世代号**丢弃过期结果（封面/文本各一套） | ✅ |
| 拖动、调整大小、保存位置 | 手写拖动/缩放（`SetCapture` + `SetWindowPos`），位置/尺寸写入组件配置 | ✅ |
| 不强制置顶 | 不设 `WS_EX_TOPMOST`；另加 `WS_EX_NOACTIVATE`，点卡片不抢 foobar2000 焦点 | ✅ |
| 主窗口最小化后仍显示 | **有条件可行（本轮发现的关键约束）**：实测组件在宿主**主线程**创建的顶层窗口，会随主窗口最小化被一起 `iconic`、随 `SW_HIDE` 被一起隐藏。对策：卡片窗口放在**自建 UI 线程**（不再属于宿主主线程窗口链）+ 可见性自愈看门狗（发现被隐藏且本应显示时重新 `ShowWindow(SW_SHOWNOACTIVATE)`）。需在正式组件阶段用真实 fb2k 复验 | ⚠️ 待复验 |
| 稳定性 | 所有封面请求带世代号与取消；UI 线程独立；资源 RAII；缺少封面用占位图 | ✅ |

---

## 四、已完成的技术验证（本机实测）

1. **玻璃探针**（`build\glassprobe\glass.cpp`，D3D11 + DXGI FLIP_SEQUENTIAL + `DXGI_ALPHA_MODE_PREMULTIPLIED` + DirectComposition + Direct2D/DirectWrite，窗口 `WS_POPUP | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP`），四种模式对照截图：
   - `accent`（`SetWindowCompositionAttribute` + `ACCENT_ENABLE_ACRYLICBLURBEHIND`，`GradientColor=0xCC1A1A1A`）：**真实模糊生效**，彩色背景被柔和扩散，圆角与文字清晰 → **采用**
   - `dwmacrylic`（`DwmExtendFrameIntoClientArea{-1}` + `DWMWA_SYSTEMBACKDROP_TYPE=DWMSBT_TRANSIENTWINDOW`）：**无效**，渲染成整块浅灰不透明面
   - `mica`（`DWMSBT_MAINWINDOW`）：同样无效
   - `opaque`：无模糊但逐像素 alpha 正常 → 作为降级形态
   - 结论：**文档化的 Win11 系统背景材质依赖非客户区/标题栏，对无边框弹出窗不生效**；改用未文档化但长期可用的 SWCA 亚克力，并保留实色降级
2. **中文排版**：`Microsoft YaHei UI` + DirectWrite 渲染中文歌名/歌手/时间正常（探针截图可见）。
3. **性能与资源**：探针常驻工作集约 45 MB（含 D3D11 设备与 D2D 资源）。正式实现采用**按需重绘**：仅在播放推进、动画、悬停变化时按 16 ms 节拍重绘，静止时停表（`SetTimer` 关闭），空闲 CPU 接近 0；卡片面积小（960×312 像素级），每帧 Direct2D 合成开销远低于音频解码。
4. **打包格式**：本机 `foo_uie_eslyric*.fb2k-component`、`foo_out_wasapis.fb2k-component` 均为 ZIP（`50 4B 03 04`），可用 `Compress-Archive` 生成。

---

## 五、foobar2000 组件侧验证

（本节内容来自实测构建与实机加载，详见 `docs\sdk-api-notes.md`）

- 工具链：VS2026（MSVC 14.51）+ Windows SDK 10.0.26100，x64 组件可以正常编译链接（`cl /LD` + `pfc.lib` / `foobar2000_SDK.lib` / `foobar2000_component_client.lib` / `shared-x64.lib`）。
- 目标宿主：`D:\foobar2000\foobar2000.exe` 为 **2.25.10 x64**（portable），组件必须与宿主同位数。
- **实机验证**（在复制出的独立测试实例 `build\sdkprobe\fb2k-test` 进行，未触碰 `D:\foobar2000` 的真实配置）：
  - 组件通过 `initquit` 在宿主主线程 `on_init` 加载，`core_api::is_main_thread()=1`，`FOOBAR2000_TARGET_VERSION=81`；
  - 组件内 `CreateWindowEx` 创建**顶层窗口**成功并 `ShowWindow` 可见；
  - `play_callback` 的回调确实在**主线程**触发（`on_playback_new_track`、`on_playback_seek` 均记录到）；
  - `now_playing_album_art_notify_manager::current_v2()` 直接返回当前曲目封面（实测 122300 字节 JPEG，头 `FF D8 FF E0`），无需自己遍历 `album_art_manager`；
  - **关键验证**：把宿主主窗口最小化后（`IsIconic(主窗口)=1`），组件在主线程创建的顶层窗口 `IsWindowVisible` 始终为 1 —— 但**随后发现它同时被 `iconic`**（`IsIconic(卡片)=1`），即「可见但被最小化」；宿主执行 `SW_HIDE` 时它也会被一起隐藏（`WM_SHOWWINDOW hide`）。说明宿主会连同主线程上的窗口一起处理 → 正式实现必须把窗口放到**独立线程**并加自愈。
- 其他已验证的构建/运行事实（详见 `docs\sdk-api-notes.md`）：
  - **只需要一个导出** `foobar2000_get_interface`（由 `foobar2000_component_client.lib` 提供，不要自己写）；缺它 = 静默不加载。
  - 本机 PlatformToolset 只有 **v145**（示例工程的 v143 必须改）；`libPPUI` 与 `foobar2000_sdk_helpers` **在本机编不过**（缺 WTL 的 `atlapp.h`）→ 组件**不能依赖 ATL/WTL**，设置页需用裸 Win32 控件自建；COM 用 SDK 自带 `Microsoft::WRL::ComPtr`。
  - `core_api::get_profile_path()` 与 `metadb_handle::get_path()` 返回 **`file://` URL**，喂 Win32 前必须 `filesystem::g_get_native_path()`；中文路径再转宽字符（本工作区路径含中文，两个坑叠加）。
  - 配置用新式 `cfg_var_modern`（`cfg_int/cfg_string/cfg_bool` + `.get()/.set()`），落盘 `profile\config.sqlite`，key 形如 `cfg_var.<大写GUID>`。
  - 组件目录结构：`profile\user-components-x64\<dll基名>\<dll>`；**只有 `*.dll` 会被加载**（无扩展名静默忽略）。
- 关键 SDK 接口均已确认存在：`play_callback`、`playback_control`、`now_playing_album_art_notify_manager`、`album_art_manager_v2`、`main_thread_callback`、`init_stage_callback`（`after_ui_init` 时再显示窗口）、`cfg_var`、`mainmenu_commands`、`preferences_page_v3`。
- 线程约束（SDK 注释原文）：
  - `play_callback` 所有回调 **只在主线程**触发；
  - `playback_control` 所有方法 **只在主线程可用**，跨线程必须走 `main_thread_callback`。
  - 因此组件内部：宿主主线程只做「取快照 + PostMessage」，全部渲染与交互在自建 UI 线程完成。

---

## 六、架构与技术方案

```
foobar2000.exe (x64) 进程内
├─ 宿主主线程
│   ├─ play_callback            → 更新播放快照（原子替换）+ PostMessage(卡片窗口)
│   ├─ now_playing_album_art... → 拿到封面原始字节 → 投递到解码线程
│   ├─ mainmenu_commands        → 显示/隐藏卡片、重置位置
│   └─ preferences_page_v3      → 设置页
├─ 封面解码线程（1 个，串行 + 世代号）
│   └─ WIC 解码 → 缩放 ≤512px → 转 BGRA 预乘 → PostMessage(卡片窗口)
└─ 卡片 UI 线程（1 个）
    ├─ 窗口：WS_POPUP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP
    ├─ 合成：D3D11 + FLIP_SEQUENTIAL(premultiplied) + DirectComposition
    ├─ 绘制：Direct2D + DirectWrite（玻璃层、封面、文本、进度条、按钮）
    ├─ 动画：自建帧时钟（16ms），缓动 + 交叉淡化 + 悬停透明度补间
    ├─ 交互：手写拖动/缩放、进度条点击与拖动、按钮命中测试、悬停检测
    └─ 配置：位置/尺寸/淡化延迟/淡化不透明度/玻璃强度/启动显示
```

**数据流与防竞态**
- 播放快照：`struct PlaybackSnapshot { generation, title, artist, length, position, playing, paused, seeked_at }`，宿主主线程写、UI 线程读，用 `SRWLOCK` 或 `std::atomic<shared_ptr>` 交换整块；
- 封面：每次请求带 `generation = 快照代次`；解码完成回传 `(generation, bytes)`，UI 线程丢弃 `generation != 当前` 的结果；
- 文本/封面过渡：进入时把当前层移到「出场层」，新层「入场层」，220–260 ms 交叉；期间再来新曲目则直接替换入场层并重置动画，保证「最新信息永远在上」。

**视觉规格**（对齐用户参考图的比例，按卡片高度等比缩放）
- 圆角 ≈ 0.07H，边距 ≈ 0.077H，封面为正方形 ≈ 0.865H，文字列距封面 ≈ 0.135H；
- 标题 ≈ 0.108H 半粗、歌手 ≈ 0.061H、时间 ≈ 0.05H；进度条高 4px（按 DPI 缩放）；
- 玻璃层：白色竖向渐变（上 10% → 下 3%）+ 1px 顶部高光 + 缓慢横向镜面带（周期 ~30s）+ 底层亚克力模糊；
- 悬停：按钮区淡入 + 整窗不透明度 0.4 → 1.0（可配置），移出延迟（默认 2s）后反向。

**依赖约束**：组件**不使用 ATL/WTL**（本机缺 WTL，`libPPUI` / `sdk_helpers` 无法编译），全部用裸 Win32 + SDK 头 + `Microsoft::WRL::ComPtr`；设置页用 `preferences_page_v3` + 自建子窗口（`CreateWindowEx` 建 `BUTTON`/`EDIT`/`STATIC`），不依赖 `CDialogImpl`。

**配置项**：启动时显示、移出延迟（0–30s）、淡化后不透明度（10–100%）、玻璃强度（弱/中/强）、卡片位置与尺寸、重置位置。

---

## 七、风险与限制

| 风险 | 影响 | 应对 |
| :-- | :-- | :-- |
| **宿主最小化会连带最小化/隐藏同线程窗口**（实测） | 直接关系到「主窗口最小化后卡片仍显示」这条需求 | 卡片窗口放自建 UI 线程（脱离宿主主线程窗口链）；再加 500ms 自愈看门狗：本应显示却 `IsIconic`/不可见时重新 `ShowWindow(SW_SHOWNOACTIVATE)`。若独立线程仍被牵连，改用「宿主回到普通态时自动恢复」的保底策略，并在交付说明中如实标注 |
| `SetWindowCompositionAttribute` 是未文档化 API | 未来 Windows 版本可能失效 | 调用失败或系统关闭透明效果时，自动降级为深色实色玻璃（不透明 0.85），布局与功能不受影响 |
| 本机缺 WTL（`atlapp.h`） | 官方示例的对话框/设置页写法不可用 | 全部裸 Win32 自建；已在探针阶段确认编译链路可用 |
| `file://` 路径 + 中文路径 | 直接当文件系统路径用会失败（err=123） | 统一走 `filesystem::g_get_native_path()` + UTF-8→宽字符转换 |
| 拖动磨砂窗口时，DWM 模糊层可能轻微滞后 | 视觉跟随感略差 | DWM 固有行为，非组件可控；卡片尺寸小，影响轻微 |
| Win+D / 切换虚拟桌面 会连同卡片一起隐藏 | 系统级行为 | 说明文档注明；不做置顶规避 |
| 系统「透明效果」关闭 / 远程桌面 | 模糊消失 | 自动实色降级 |
| 参考项目 GPLv3 | 复制代码会有传染风险 | 只迁移设计思想与算法，独立实现，不复制代码/样式/资源 |
| 多显示器 DPI 变化 | 尺寸/字体错位 | `WM_DPICHANGED` 重建资源、按 `GetDpiForWindow` 布局 |
| 宿主为 x64，组件必须 x64 | 位数不匹配无法加载 | 显式构建 x64；说明文档标注 |

---

## 八、开发计划与交付物

| 阶段 | 内容 | 产出 |
| :-- | :-- | :-- |
| 0 | 复验「独立线程窗口 + 宿主最小化」行为，确定自愈策略 | 结论写回本文件 |
| 1 | 组件骨架：入口、UI 线程、窗口、DComp/D2D 渲染管线、亚克力 + 降级 | 可显示空卡片 |
| 2 | 播放数据：快照、播放回调、歌词字段、进度插值、按钮与跳转 | 功能可用 |
| 3 | 封面：通知 + 解码线程 + 世代号 + 双缓冲交叉淡化 + 占位图 | 封面正确 |
| 4 | 交互与动画：悬停淡化、拖动/缩放、位置持久化、切歌过渡 | 体验完整 |
| 5 | 设置页 + 主菜单 + 打包 + 真实 fb2k 验证 | `.fb2k-component` |

交付物：
1. 可安装组件 `foo_floatcard.fb2k-component`（x64）
2. 完整源码（`src\`）+ 一键构建脚本（`build\build.bat`）
3. 构建与安装说明 `docs\install-notes-card.md`
4. 借鉴点与限制说明（并入本文件与 README）

---

## 九、需要确认的事项

1. **默认形态**：卡片默认 640×208（96 DPI），首次启动时出现在主屏右下角、随 foobar2000 启动显示（均可在设置页改）。是否接受？
2. **窗口层级**：不置顶；点卡片不会抢走 foobar2000 的键盘焦点（`WS_EX_NOACTIVATE`）。是否接受？
3. **玻璃色调**：默认深色玻璃 + 白字（贴合参考图）；另提供「浅色玻璃」「跟随系统主题」选项。默认深色是否接受？
4. **版本范围**：只做 x64（你的 foobar2000 是 x64）；不额外发布 32 位。是否接受？

以上四点若无异议，回复「开始开发」即可，我将按下表推进并在每个阶段给出可运行版本。