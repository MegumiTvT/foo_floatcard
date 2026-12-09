# BetterLyrics 源码分析报告（供 foobar2000 原生 C++ 组件参考）

> 分析对象：`D:\New project\foobar2000动态效果\refs\BetterLyrics-dev\BetterLyrics-dev`（只读，未修改任何文件）
> 分析时间：2026-10-23（Asia/Shanghai）
> 目标读者：准备用 Win32 + Direct2D 给 foobar2000 写原生 C++ 组件（歌词 / 封面 / 动效）的开发者

---

## 0. 阅读须知

### 0.1 证据等级标注

本报告对每一条结论标注证据等级，避免把推断当事实：

| 标记 | 含义 |
| :-- | :-- |
| **【事实】** | 在源码中直接读到，附文件路径与行号/类名/方法名 |
| **【推断】** | 由代码结构推导出的行为结论，未逐行验证或在运行时验证过 |
| **【未验证】** | 依赖外部信息（NuGet 包内部实现、第三方库许可、系统行为），本机无法确认 |

路径约定：
- 源码根 = `refs\BetterLyrics-dev\BetterLyrics-dev`
- `CORE\` = `src\BetterLyrics.DotNet\BetterLyrics.Core\`
- `APP\` = `src\BetterLyrics.DotNet\BetterLyrics.WinUI3\BetterLyrics.WinUI3\`
- `SDK\` = `src\BetterLyrics.DotNet\BetterLyrics.Sdk\`

### 0.2 一句话结论

BetterLyrics 是一个**「一个窗口类 + 多种宿主形态」**的 WinUI 3 桌面歌词应用：歌词不是 XAML 排版，而是 **Win2D 逐帧自绘**（文字预烘焙成白色蒙版，再用 4 停渐变 + AlphaMask 做逐字卡拉 OK）；窗口形态全部靠 **Win32 句柄操作**（`WS_EX_TRANSPARENT` 穿透、`SHAppBarMessage` 占位、`SetParent` 到 WorkerW/任务栏）；材质走 **WinUI3 `SystemBackdrop`（Transparent）而非 Acrylic/Mica**，模糊完全自绘并缓存成 RT。

对 foobar2000 组件开发而言：**Win32 技巧 ≈ 100% 可迁移；Win2D/Composition 用法 ≈ 0% 直接可迁移，但算法与状态机 100% 可迁移**。

---

## 1. 整体架构

### 1.1 工程分层

**【事实】** 三个 C# 工程，依赖方向单向向下（APP → SDK/Core，Core 不引用 APP）：

| 工程 | 路径 | 目标框架 | 角色 |
| :-- | :-- | :-- | :-- |
| BetterLyrics.Core | `CORE` | `net10.0;net10.0-windows10.0.26100.0` | 领域模型、服务实现、算法、设置、ViewModel |
| BetterLyrics.Sdk | `SDK` | 同上 | 插件/扩展契约（仅依赖 `NLanguageTag 4.1.2`） |
| BetterLyrics.WinUI3 | `APP` | `net10.0-windows10.0.26100.0`，`TargetPlatformMinVersion 10.0.19041.0` | UI、窗口、Win32 互操作、渲染器、Provider 适配 |

**【事实】** `APP\BetterLyrics.WinUI3.csproj` 关键点：`UseWinUI=true`、`DISABLE_XAML_GENERATED_MAIN`（自写 `Program.Main`）、`AllowUnsafeBlocks=true`、`ApplicationIcon=Logo.ico`。

**【事实】** Core 侧枚举目录 `CORE\Enums\` 明确暴露了它支持的"形态空间"：`BackdropType`、`LyricsWindowMode`、`WindowType`、`FPS`、`EasingType`、`EaseMode`、`ImageSwitchType`、`PaletteGeneratorType`、`WindowPixelSampleMode`、`DockPlacement`、`TaskbarPlacement`、`TitleBarArea`、`LyricsWindowState`、`LyricsWindowHideReason`、`NowPlayingLayoutMode`、`AmbientBackgroundStyle`、`AmbientOverlayEffect`、`AmbientElement`、`ComponentType`、`LyricsEffectScope`、`WordByWordEffectMode`。

> **【推断】** 这种"枚举驱动的形态矩阵"是它能在同一套渲染代码上支持桌面浮窗/任务栏/Dock/壁纸/全屏的关键：形态差异被压缩成 `LyricsWindowStatus` 上的布尔与枚举字段，而不是 N 个独立的窗口类。

### 1.2 关键依赖（对本任务的取舍意义）

**【事实】** `APP\BetterLyrics.WinUI3.csproj`：

| 包 | 版本 | 用途 | 对 C++ 迁移的意义 |
| :-- | :-- | :-- | :-- |
| Microsoft.WindowsAppSDK | 2.5.1 | WinUI3 宿主 | 不可迁移（Win32 直连） |
| Microsoft.Graphics.Win2D | 1.4.0 | 2D 渲染/效果 | 换 Direct2D，**算法可迁移** |
| WinUIEx | 2.9.3 | 窗口扩展、`TransparentTintBackdrop`、`WindowMessageMonitor` | 换 Win32/DWM |
| DevWinUI | 10.4.2 | 控件库 | 不迁移 |
| CommunityToolkit.WinUI.* | 8.2.251219 | Behaviors/Media/Triggers 等 | 不迁移 |
| Vanara.PInvoke.{User32,Gdi32,Shell32,DwmApi} 5.0.7 | — | Win32 P/Invoke | **可直接对应 Win32 API** |
| ComputeSharp.D2D1.WinUI | 3.2.0 | C# 写 HLSL → D2D1 自定义效果 | 换 `ID2D1Effect` + 自编译 HLSL |
| Vortice.Direct3D11 | 3.8.3 | D3D11 纹理互操作 | 可迁移（D3D11 原生） |
| Dubya.WindowsMediaController.Jayfunc | 2.5.6 | GSMTC 封装 | 换 C++/WinRT `GlobalSystemMediaTransportControlsSessionManager` |
| FlaUI.UIA3 5.0.0 + Interop.UIAutomationClient | 10.19041.0 | UI Automation（找任务栏） | 换原生 UIAutomationCore 或 `FindWindowEx` |
| H.NotifyIcon.WinUI | 2.4.1 | 托盘 | 换 `Shell_NotifyIcon` |
| SpoutDx.Net.Interop.MultiPlatform | 0.1.0 | Spout 纹理共享（给 OBS） | 可迁移（Spout SDK 本身是 C++） |

**【事实】** `CORE\BetterLyrics.Core.csproj` 中与本任务相关的：`SixLabors.ImageSharp 3.1.12`（解码/采样）、`Impressionist.Next.Jayfunc 1.0.0`（调色板量化 + HCT 选择）、`NAudio 3.1.0`（WASAPI loopback 频谱）、`Lyricify.Lyrics.Helper.Jayfunc 0.1.4`（LRC/QRC/KRC/TTML 解析）、`CommunityToolkit.Mvvm 8.4.2`、`LiteDB 5.0.21` + `Microsoft.Data.Sqlite` + `Dapper`（缓存/历史）。

**【事实】** `SDK\BetterLyrics.Sdk.csproj` 有 `<PackageLicenseExpression>GPL-3.0-or-later</PackageLicenseExpression>`（记住这一点，§8 会用到它与仓库 LICENSE 的表述差异）。

### 1.3 MVVM 结构

**【事实】** `APP\Program.cs`：

- 单实例：`AppInstance.FindOrRegisterForKey("MySingleInstanceApp")`，重定向用 `CreateEvent` + `CoWaitForMultipleObjects` + `SetForegroundWindow`（`:84-102`、`:353-389`）。
- 启动：`[STAThread] Main` → `ComWrappersSupport.InitializeComWrappers()` → `Application.Start(...)` 内建 `DispatcherQueueSynchronizationContext`、注册 `CodePagesEncodingProvider`、`ConfigureServices()`（`:57-75`）。
- DI：`ServiceCollection` + `AddHttpClient`（`SocketsHttpHandler.PooledConnectionLifetime = 5min`），最后 `Ioc.Default.ConfigureServices(...)`（CommunityToolkit.Mvvm 的 `Ioc` 静态定位器）（`:231-340`）。
- 生命周期差异化：全局 `AddSingleton`（`ISmtcService`、`IGsmtcService`、`IWindowManagerProvider`、部分页面 VM），页面级 `AddTransient`。
- 协议激活：`betterlyrics://settings|lyrics/card|lyrics/search|player|stats` → 五种窗口（`:149-229`）。

**【事实】** `APP\Views\BaseWindow.cs` 统一做 MVVM 收尾：首次 `Activated` 注册 `WeakReferenceMessenger.Default.RegisterAll(this)`；`Closed` 时 `UnregisterAll()` → `OnWindowClosed(this)` → `ViewMemoryLeakTracker.CollectTransientViewModels(...)` → `Content = null` → `IsActive = false`（`:29-86`）。

> **【推断】** 这是 WinUI3 里防"页面 → VM → 消息总线"三方互持导致泄漏的标准打法。对应到 C++：不要给每个窗口挂全局回调列表；用弱引用注册表 + 窗口销毁时显式反注册（foobar2000 组件是 DLL，宿主进程常驻，泄漏会累积）。

**【事实】** `APP\App.xaml.cs`：`OnLaunched` 先开 `SystemTrayWindow`（目的是拿它的 `DispatcherQueue` 初始化 `IAppUIThreadProvider`），再按 `GeneralSettings.AutoStartLyricsWindow` + `WindowBoundsRecords.Where(x => x.IsDefault)` 逐个开 `NowPlayingWindow`（`:50-150`）。

> **【推断】** "托盘窗口当 UI 线程锚点"是因为 WinUI3 的 DispatcherQueue 依附于首个窗口，先建一个永不可见的宿主最稳。C++ 侧对应物是：组件初始化时 `CreateWindowEx` 一个隐藏 message-only 窗口，所有跨线程投递 `PostMessage` 到它。

### 1.4 C++ 侧建议的模块切分（【推断】，非源码事实）

| BetterLyrics 模块 | 建议 C++ 模块 | 说明 |
| :-- | :-- | :-- |
| `CORE\Implementations\Services\GsmtcService` | `MediaSource` 抽象基类 | 一个接口，多实现（本地 metadb / SMTC / 内存读取） |
| `CORE\Helpers\ValueTransition` + `EasingHelper` | `Anim.h`（header-only） | 纯数学，零依赖，直接抄思路重写 |
| `CORE\Helpers\PaletteHelper` + `ColorHelper` | `Palette.cpp`（自实现 HCT/Wu） | ImageSharp/Impressionist 不可用，需自写量化 |
| `APP\Renderer\**` | `Render\*.cpp`（D2D） | 每个 Renderer = 一个可组合的"图层" |
| `APP\Providers\WindowManagerProvider` | `HostWindow.cpp` | 全部 Win32 |
| `APP\Hooks\**` | `Hook\*.cpp` | 全部 Win32 |

---

## 2. 窗口管理

### 2.1 窗口清单与实现技术

**【事实】** 全部窗口类都在 `APP\Views\`，宿主能力在 `APP\Providers\WindowManagerProvider.cs`（单例，静态 `List<object> _activeWindows` / `_activeAppBars`）。

| 形态 | 类 | 关键技术 | 证据 |
| :-- | :-- | :-- | :-- |
| 桌面浮窗 / 桌面歌词 | `NowPlayingWindow` | `AppWindow` + `WS_EX_LAYERED\|WS_EX_TRANSPARENT` + `OverlappedPresenter` + `AppWindowPresenterKind.FullScreen` | `NowPlayingWindow.xaml.cs:184-237`、`WindowManagerProvider.cs:435-508` |
| Dock / 工作区占位 | 同 `NowPlayingWindow`（`IsWorkArea=true`） | `SHAppBarMessage(ABM_NEW/QUERYPOS/ABM_SETPOS/ABM_REMOVE)` + `APPBARDATA` | `WindowManagerProvider.cs:545-586,611-665` |
| 任务栏内嵌 | 同 `NowPlayingWindow`（`IsPinToTaskbar=true`） | FlaUI UIA 找 `Shell_TrayWnd` → `SetParent` + `WS_CHILD` | `Hooks\TaskbarHook.cs:102-173,538-544` |
| 壁纸层（桌面图标之下） | 同 `NowPlayingWindow`（`IsWallpaper=true`） | `Progman` + `SendMessageTimeout(0x052C)` → `WorkerW` → `SetParent` | `Hooks\WorkerWHook.cs:51-76` |
| 全屏 | 同 `NowPlayingWindow` | `AppWindow.SetPresenter(AppWindowPresenterKind.FullScreen)` | `NowPlayingWindow.xaml.cs:184-237` |
| Toast 浮层 | `NowPlayingToastWindow` / `ToastOverlayWindow` | 同浮窗，`BackdropType.Transparent` | `NowPlayingToastWindow.xaml.cs:36`、`ToastOverlayWindow.xaml.cs:32` |
| 托盘 | `SystemTrayWindow`（永不可见）+ `H.NotifyIcon` | `BackdropType.Transparent` | `SystemTrayWindow.xaml.cs:13` |
| 歌词窗切换器 | `LyricsWindowSwitchWindow` | 同浮窗 | `.xaml.cs:38` |
| 设置 / 曲库 / 歌词搜索 / 分享 / 统计 | `SettingsWindow`、`MusicGalleryWindow`、`LyricsSearchWindow`、`LyricsShareWindow`、`StatsDashboardWindow` | 常规 `Window`，`WindowExtensions.Init` 默认 `DesktopAcrylic` | `Program.cs:149-229`、`Extensions\WindowExtensions.cs:31-39` |

> 注意：只有"设置类"窗口用默认的 `DesktopAcrylic`；**所有歌词/浮层/任务栏/壁纸窗口都显式传 `BackdropType.Transparent`**（`grep "backdropType:"` 5 处命中，全部 Transparent）。这是重要取舍：桌面歌词要全透明自绘，任何系统材质都会污染背景。

### 2.2 逐项 Win32 技术细节

**【事实】** `APP\Providers\WindowManagerProvider.cs`：

```csharp
// 点击穿透
SetWindowLongPtr(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED | WS_EX_TRANSPARENT);
```

- 取句柄：`FrameworkElement` 走 `XamlRoot.ContentIslandEnvironment.AppWindowId.GetWindowHandle()`，`Window` 走 `WindowNative.GetWindowHandle`（`:235-245`）。
- 穿透 `SetIsClickThrough`（`:435-457`）；无边框 `SetIsBorderless` 去 `WS_CAPTION | WS_THICKFRAME`（`:459-474`）；子窗口 `SetIsChildWindow` 切 `WS_POPUP` ↔ `WS_CHILD`（`:476-493`）。
- 置顶 `SetIsAlwaysOnTop` **仅当 `AppWindow.Presenter.Kind == Overlapped`** 才走 WinUIEx（`:495-508`）——因为全屏 presenter 下 `SetWindowPos(HWND_TOPMOST)` 会被系统接管。
- Alt-Tab 隐藏：`AppWindow.IsShownInSwitchers`（`:510-522`）。
- 移动：`AppWindow.Move(PointInt32)` + `AppWindow.Resize(SizeInt32)`（`:524-539`）。
- 任务栏进度：`TaskbarList.SetProgressState/SetProgressValue`（`:588-602`）。
- 关闭语义：`CloseWindow` 先置 `IsClosingProgrammatically`，避免把"程序主动关闭"记成"用户隐藏"（`:151-164`）。
- 退出序列：`SaveCurrentPlaybackPosition` → `PlaybackStateService.TryWriteImmediately` → `SettingsService.TryWriteImmediately` → 释放 AppBar → `Program.DisposeServices()` → `Environment.Exit(0)`（`:396-417`）。

**【事实】** `APP\Views\NowPlayingWindow.xaml.cs` 的关键工程细节：

- 构造：`new WindowMessageMonitor(this)`（WinUIEx.Messaging）拿原生消息；`User32.RegisterWindowMessage("TaskbarButtonCreated")`；`this.Init(..., backdropType: BackdropType.Transparent)`（`:83-103`）。
- 拖拽区：`AppWindow.TitleBar.SetDragRectangles([...])`，坐标按 `RootGrid.XamlRoot.RasterizationScale` 换算（`:502-536`）。
- 置顶兜底：`AsyncPoller` **周期性重复** `SetIsAlwaysOnTop(this, true)`（`:324-343`）——【推断】因为某些全屏游戏/播放器会抢 Z 序。
- 锁定/穿透：壁纸模式 `WorkerWHook.PinToDesktop(this)`；普通锁定用 `OverlayInputHelper` 做命中检测后切换穿透；`IsAlwaysHideUnlockButton` 且不需要播放条交互时可整体穿透（`:345-399`）。
- AppBar 让位：`WM_APPBAR_CALLBACK` 的 `ABN_POSCHANGED / ABN_STATECHANGE / ABN_FULLSCREENAPP` 一律 `MoveAndResize(GetAppBarBounds())`（`:114-138`）——其他应用全屏时会**主动让位**。
- 壁纸变更重挂：`WM_SETTINGCHANGE == "Desktop"` 且 `IsWallpaper && IsLocked` → `UnpinFromDesktop` + `PinToDesktop`（`:167-181`）。
- 任务栏缩略图按钮：`WM_COMMAND`/`THBN_CLICKED` → `PreviousAsync/Pause/Play/NextAsync`（`:139-166`）。
- 关闭按钮刻意 `AppWindow.Hide()` + `Task.Delay(200)` + `PostMessage(WM_CLOSE)`，注释解释了"指针停在按钮上时窗口无法回收"的坑（`:709-726`）。

### 2.3 局部可点（锁定态）——**不是** WM_NCHITTEST

**【事实】** `APP\Helpers\OverlayInputHelper.cs`（`:27-124`）：50ms `DispatcherTimer` + `User32.GetCursorPos` + `TransformToVisual(null)` × `XamlRoot.RasterizationScale` + `ClientToScreen`，自己算屏幕矩形判断光标是否落在注册元素上，进出切换 `SetIsClickThrough`。

> **【推断】** 选择轮询而非 `WM_NCHITTEST` 子类化，是因为 WinUI3 窗口的点击路由由 XAML island 处理，子类化 NCHITTEST 会破坏 XAML 自身的命中逻辑。**C++ 侧不推荐照抄**：原生窗口直接子类化 `WM_NCHITTEST` 返回 `HTTRANSPARENT` 更省、更准（见 §9 表 B）。

### 2.4 位置 / 尺寸持久化

**【事实】** 持久化模型是 `CORE\Models\Settings\LyricsWindowStatus.cs`（26.5K，~285 行，`ObservableObject` + JSON 序列化）：

| 字段 | 默认值 | 作用 |
| :-- | :-- | :-- |
| `WindowBounds` (`AppRect`) | `new(100,100,800,500)` | 位置+尺寸（`:151`） |
| `MonitorBounds` (`AppRect`) | — | 所在显示器矩形，用于反向校验（`:158`） |
| `MonitorDeviceName` | `""` | `\\.\DISPLAYx`，多显示器找回（`:68`） |
| `DockHeight` | `64` | Dock 模式高度（`:154`） |
| `DockPlacement` | `Top` | `Top/Bottom`（`:161`） |
| `IsWorkArea` / `IsWallpaper` / `IsPinToTaskbar` / `IsFullscreen` / `IsMaximized` | `false` | 形态开关 |
| `FPS` | `Hz60` | 帧率（`:249`） |
| `EnvironmentSampleMode` | `WindowEdge` | 屏幕取色区域 |
| `PaletteGeneratorType` 等 6 个权重 | `WuQuantizer`, 1.0/-0.75/3.0/75/25 | 调色板参数（`:191-206`） |
| `LyricsCardStyleKey` | `"LyricsCardStickyNoteStyle"` | 卡片样式（`:243`） |
| `WindowState` / `HideReasons` / `IsUserHidden` / `IsClosingProgrammatically` | — | 运行态语义（`:260-282`） |
| `IsOverlayInputHelperRunning` 等 | `[JsonIgnore]` | 不落盘（`:254-256`） |

**【事实】** 写回路径：`NowPlayingWindow` 订阅 `AppWindow.Changed`，判 `DidPositionChange|DidSizeChange|DidPresenterChange`，**排除**最大化/全屏/壁纸锁定态后，经 `Debouncer` 写 `WindowBounds` 并 `UpdateMonitorNameAndBounds()`（`:605-692`）。

### 2.5 多显示器与 DPI

**【事实】** 显示器枚举没用 WinUI 的 `DisplayArea`，而是纯 Win32（`APP\Providers\MonitorProvider.cs`）：

- `User32.EnumDisplayDevices` 双层枚举（适配器 → 至少一个物理监视器，过滤虚拟/镜像），`Distinct()` 去重（`:42-66`）。
- `User32.EnumDisplaySettings(ENUM_CURRENT_SETTINGS)` 拿 `dmPosition/dmPelsWidth/dmPelsHeight`；禁用/离线的屏回退 `ENUM_REGISTRY_SETTINGS`；最终回退 `1920×1080`（`:68-93`）。
- 主屏判定 `DISPLAY_DEVICE_PRIMARY_DEVICE`（`:95-113`）。

**【事实】** 变更通知 `APP\Hooks\MonitorHook.cs`：自建 `RegisterClass` + **顶层** `CreateWindowEx(WS_OVERLAPPED)`（注释说明 message-only 收不到 `WM_DISPLAYCHANGE` 广播），并 `RegisterPowerSettingNotification(GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE)` 监听 `PBT_POWERSETTINGCHANGE`（`:19-63`）。

**【事实】** 显示器热插拔后的窗口迁移：`NowPlayingWindow.CalculatePlacement(...)` 用相对偏移 + `Math.Clamp` 迁入目标屏，尺寸取 `Math.Min`；`IsNearlyEqual(..., 3)` 用 **3px 容差**判断"原本就是全屏"（`:291-315`）；`MoveToTargetMonitorIfNeeded()` 按 `MonitorDeviceName` 找回（`:437-460`）。

**【事实】** DPI 处理三处：

1. XAML 层一律 `XamlRoot.RasterizationScale`（拖拽区 `:502-536`、`OverlayInputHelper:27-124`）。
2. 壁纸层子类化窗口时 `SetThreadDpiHostingBehavior(DPI_HOSTING_BEHAVIOR_MIXED)`，并在子类过程**直接吞掉** `WM_DPICHANGED / WM_GETDPISCALEDSIZE / WM_DPICHANGED_BEFOREPARENT / WM_DPICHANGED_AFTERPARENT` 返回 0（`Hooks\WorkerWHook.cs:111-119`）——防止在被 `SetParent` 到 WorkerW 后 Windows 重新缩放。
3. 画布用 `sender.Dpi` 建 `CanvasRenderTarget`（`Renderer\CompositionRenderer.cs:34-41`），即渲染分辨率跟随屏幕 DPI。

> **【推断】** 它**没有**实现 per-monitor-v2 的 `WM_DPICHANGED` 手动重排（只有"吞消息"和 XAML 自动缩放）。跨屏拖动时可能出现一瞬间的尺寸跳变，靠 `AppWindow.Changed` + `Debouncer` 自愈。C++ 侧应显式处理 `WM_DPICHANGED`：`SetWindowPos` 用 `lParam` 的 `rcSuggestedRect`，并按新 DPI 重建资源（D2D 位图与文字布局）。

### 2.6 壁纸层（WorkerW）细节

**【事实】** `APP\Hooks\WorkerWHook.cs`：

- `FindWindow("Progman")` → `SendMessageTimeout(hProgman, 0x052C, ...)` 触发 WorkerW 生成 → `FindWindowEx(hProgman, HWND.NULL, "WorkerW")`（`:51-60`）。
- `SetWindowSubclass` 包裹 `SetParent(windowHandle, _hWorkerW)`，再 `RepositionWindow`（`ScreenToClient(_hWorkerW)` + `SetWindowPos(SWP_NOZORDER|SWP_NOACTIVATE)`）（`:67-76,224-237`）。
- 壁纸切换：`WM_SETTINGCHANGE` + `SPI_SETDESKWALLPAPER` → 全部 Unpin → `Task.Delay(800)` → 全部 Pin（`_isRepinning` 防重入）（`:121-153`）。
- WorkerW 位置变化：`SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, ..., WINEVENT_OUTOFCONTEXT)` 只监听 WorkerW 的进程/线程，配 200ms `System.Timers.Timer` 去抖后重新定位（`:158-222`）。

> **【推断】** 800ms 延迟是经验值，覆盖 Explorer 重建 WorkerW 的时间窗。C++ 侧应改为"监听 `EVENT_OBJECT_CREATE/DESTROY` + 重试 N 次"，而不是固定 sleep。

### 2.7 任务栏内嵌细节

**【事实】** `APP\Hooks\TaskbarHook.cs`：

- 用 FlaUI UIA3 按 `ByClassName("Shell_TrayWnd")`（主）/`"Shell_SecondaryTrayWnd"`（副屏）找任务栏，用 `BoundingRectangle.IntersectsWith(目标显示器)` 匹配（`:102-173`）。
- 挂载：`SetIsChildWindow(true)` + `User32.SetParent(_targetHwnd, taskbarHwnd)`（`:538-544`）。
- 找空位：枚举 `TrayNotifyWnd`、`MSTaskListWClass`/`MSTaskSwWClass`、Win11 的 `Windows.UI.Input.InputSite.WindowClass`/`Taskbar.TaskbarFrameAutomationPeer`/`SystemTray.*`，再用 `User32.EnumChildWindows` 按系统类名白名单排除（`Start`、`TrayNotifyWnd`、`MSTaskSwWClass`、`Windows.UI.Core.CoreWindow`、`TrayClockWClass`…），把占用区间排序合并，取宽度 >20px 的连续空白，按 `TaskbarPlacement.Left/Right/Center/Auto` 选最宽空白（`:242-536`）。
- 幽灵占位防抖：第三方窗口句柄消失后，若 `IsWindow` 仍在且 Y 落在任务栏带内就继续占位，否则按 `LastSeen` 给 **2.5s** 宽限（`:402-455`）。
- 定位：`SetWindowPos(_targetHwnd, HWND_TOPMOST, relativeX, relativeY, w, h, SWP_NOACTIVATE|SWP_NOZORDER)` + `Debouncer 100ms` + `AsyncPoller` 轮询（`:196-240`）。
- 卸载：`SetParent(HWND.NULL)` + `SetIsChildWindow(false)` + 恢复 `WindowBounds`（`:61-91`）。

> **【推断】** 这是全仓库**最脆弱**的一处：依赖 Win11 任务栏内部 XAML 类名与 UIA 树。C++ 侧如果要复刻，建议直接用 `EnumChildWindows` + `GetWindowRect`（不引 UIA），并把类名白名单做成配置以便跟随系统更新。

---

## 3. 音乐信息获取

### 3.1 数据源矩阵

**【事实】** 它有**四条**独立的元数据来源，统一进 `IGsmtcService`：

| 来源 | 实现 | 触发条件 | 证据 |
| :-- | :-- | :-- | :-- |
| GSMTC（读别的播放器） | `IMediaManagerProvider` → `MediaManagerProvider` / `MediaSessionProvider` | 默认 | `GsmtcService.cs:357-362`、`MediaSessionProvider.cs:48-138` |
| 本地曲库（内置播放器） | `SmtcService`（`Windows.Media.Playback.MediaPlayer`，**发布** SMTC 而非读取） | 用内置播放器时 | `Services\SmtcService.cs` |
| 内存读取（无 SMTC 的播放器） | `_memoryReader` + `MemoryReaderConfig`（CurrentTime/TotalDuration 指针 + `ValueType`/`UnitScale`） | 用户配置 | `GsmtcService.cs:535-547,854-875` |
| LX Music SSE | `EventSourceReader` 订阅 `progress`/`duration`/`picUrl` | 用户配置 | `GsmtcService.cs:745-852` |

**【事实】** 会话选择 `GetCurrentDesiredSession()`（`GsmtcService.cs:632-677`）三级优先：

1. 正在播放：聚焦会话 > 当前期望会话 > 任意 `playing`；
2. 暂停：聚焦 > 当前；
3. 兜底 `enabledSessions.FirstOrDefault()`。

比较一律用 `SessionId` 字符串而非对象引用，注释说明 provider 实例可能重建（`:679-692`）。

**【事实】** `MediaSessionProvider`（`APP\Providers\MediaSessionProvider.cs`）：

- 元数据：`TryGetMediaPropertiesAsync()` → Title/Artist/AlbumTitle/Genres + `Thumbnail.ToByteArrayAsync()`（`:48-63`）。
- 播放状态：`GetPlaybackInfo()` → `PlaybackStatus`（`:65-89`）。
- 时间轴：`GetTimelineProperties()` → Position/EndTime（`:97-108`）。
- 控制：`TryPlayAsync/TryPauseAsync/TryStopAsync/TrySkipNextAsync/TrySkipPreviousAsync/TryChangePlaybackPositionAsync(ticks)`（`:110-138`）。
- 构造里主动 `RefreshPlaybackStatus()`，注释：否则 `MediaManager.Start()` 期间已存在的会话会停在 `Stopped`，导致"正在播放优先"失效。

**【事实】** 事件订阅共 6 个（`MediaManagerProvider.cs:46-57`）：`OnAnySessionOpened/Closed`、`OnFocusedSessionChanged`、`OnAnyMediaPropertyChanged`、`OnAnyPlaybackStateChanged`、`OnAnyTimelinePropertyChanged`。会话集合用 `ConcurrentDictionary<string, IMediaSessionProvider>` 按 SessionId 增删（`:108-124`）。

**【事实】** 元数据变更去抖 **1000ms** 后才处理（`GsmtcService.cs:458-462`），核心 `OnAnyMediaPropertyChangedCoreAsync`（`:483-604`）还会**额外**调一次 `TryRefreshTimelinePropsAsync()`，注释解释：暂停态切歌时 EndTime 会停留上一首。

**【事实】** 若干"脏活"都在这一层做掉：Apple Music 用 `" — "` 拆 Artist 得 album、去 `" - Single"/" - EP"`；从 `Genres` 里解析 `ExtendedGenreFiled.NetEaseCloudMusicTrackID/QQMusicTrackID/FileName`；内置播放器把文件名塞进 `Genres` 供自己回读（`SmtcService.cs:576-618`）。

> **【事实+推断】** "用 Genres 当自定义信息通道"是 GSMTC 的实用 trick：`GlobalSystemMediaTransportControlsSessionMediaProperties` 只有固定字段，`Genres` 是唯一可读写的自由字符串数组。

### 3.2 进度平滑推进（**最值得抄的一段**）

**【事实】** 分两层：

**第一层：服务层不做插值。** `OnAnyTimelineChangedCore` 直接把 GSMTC 的 `CurrentTime`/`EndTime` 写到属性（`GsmtcService.cs:391-408`）。GSMTC 时间轴事件频率由播放器决定（通常 1s 或更稀），不能当帧时钟用。

**第二层：渲染层用"帧时钟 + 阈值纠偏"。** `APP\Controls\NowPlayingCanvas.xaml.cs`：

```csharp
if (_gsmtcService.CurrentIsPlaying) { _songPosition += elapsedTime; }
```

（`:1804-1812`，`elapsedTime` 是 `CanvasAnimatedControl.Update` 的帧间隔）

纠偏在 `Receive(CurrentPositionChangedMessage)`（`:2035-2052`）：

```csharp
var diff = Math.Abs(_songPosition.TotalMilliseconds - realPosition.TotalMilliseconds);
if (diff >= timelineSyncThreshold) { _songPosition = realPosition; }   // 硬对齐
if (diff >= timelineSyncThreshold + 5000) { RequestRelayout(); }       // 偏差过大重排
```

- `timelineSyncThreshold` 来自 `CurrentMediaSourceProviderInfo.TimelineSyncThreshold`，即**按播放器可配**（每个源的时间轴精度不同）。
- 只有 `CurrentIsPlaying` 为真才推进本地时钟；暂停时冻结。

> **【推断】** 这比"插值/缓动追帧"更稳：歌词逐字进度必须与真实时间严格线性（否则卡拉 OK 渐变会跳），所以它选"本地线性时钟 + 越界即校正"，而不是弹簧追赶。C++ 侧在 foobar2000 里可以直接 `playback_control::playback_get_position()` 每帧读——即**根本不需要纠偏逻辑**，这是宿主内组件的天然优势（见 §9）。

### 3.3 播放控制与副作用

**【事实】** `ChangeLyricsLineAsync(int index)` 取 `LyricsLines[index].StartMs/1000.0` 后转发 `TryChangePlaybackPositionAsync`（`GsmtcService.cs:196-200`）——点歌词 seek 的实现就这一句（UI 侧 `NowPlayingCanvas.xaml.cs:986-1000`）。

**【事实】** Scrobble：`TargetScrobbledDuration = Duration/2`（`Duration==0` 时用 30s），`System.Timers.Timer` 1s 累加，达阈值写本地 `PlayHistoryService` + Last.fm（`GsmtcService.cs:270-307,420-451,722-726`）；`CurrentPosition.TotalSeconds == 0` 时重置。

**【事实】** 任务栏进度条联动：`OnCurrentIsPlayingChanged` → `SetTaskbarProgressState`；`OnCurrentPositionChanged` → `SetTaskbarProgressValue(value/Duration)`（`:877-887`）。

---

## 4. 封面显示管线

### 4.1 完整链路

**【事实】** 从字节到屏幕的 6 段：

```
SMTC Thumbnail (byte[])  ─┐
                          ├─► AlbumArtSearchService.SearchAsync(songInfo, bufferFromSMTC, ignoreCache, token)
本地曲库 LocalAlbumArtPath ┘        │
                                    ├─ 远程源: FileHelper.ReadAlbumArtCache / WriteAlbumArtCache (磁盘)
                                    ▼
                         GsmtcService.AlbumArtBytes (byte[])
                                    │  [ObservableProperty] → AlbumArtBytesChangedMessage
                                    ▼
        ImageSwitcher (XAML, 卡片/封面区)          NowPlayingCanvas (Win2D, 背景)
        双 Image 交叉淡化                          _ = ReloadCoverBackgroundResourcesAsync()
                                                    → CanvasBitmap.LoadAsync(Canvas, stream)
                                                    → CoverBackgroundRenderer.SetCoverBitmap()
```

【事实】关键代码位置：
- `CORE\Implementations\Services\AlbumArtSearchService.cs:80-120`：提供者 `switch`——`Local`（扫曲库，`MetadataComparer.CalculateScore` 模糊打分取最高分）、`SMTC`（直接用 buffer，**不落盘**并立即 `return`）、`iTunes`（依次试 `us/cn/jp/kr`，把 `artworkUrl100` 的 `100x100bb.jpg` 换成 `{size}x{size}bb.jpg`）、`Kugou`、`LastFm`。
- 磁盘缓存：`FileHelper.ReadAlbumArtCache(songInfo, ".jpg", provider.GetCacheDirectory())` → 失败才请求 → 成功后 `WriteAlbumArtCache`；`ignoreCache=true` 跳过读（`:68-78,122-136`）。
- URL 内存缓存：`ConcurrentDictionary<string,string?> _albumArtUrlCache`，key = `"{source}|{size}|{artist}|{album}|{title}"`，**超过 1000 条直接 `Clear()`**（`:160-213`）。
- `TargetAlbumArtSize` 可配，影响请求分辨率。
- `CORE\Implementations\Services\GsmtcService\GsmtcService.AlbumArtUpdater.cs:168-182`：`AlbumArtBytes = await Task.Run(() => _albumArtSearchService.SearchAsync(...))`，`CurrentSongInfo == Placeholder` 时置 `null`。
- `APP\Controls\NowPlayingCanvas.xaml.cs:1845-1880`：`InMemoryRandomAccessStream` + `DataWriter` 写字节 → `CanvasBitmap.LoadAsync(Canvas, stream)` → `_coverRenderer.SetCoverBitmap(bitmap)`。
- `APP\Controls\NowPlayingCanvas.xaml.cs:1995-1998`：`Receive(AlbumArtBytesChangedMessage)` 里 `_ = ReloadCoverBackgroundResourcesAsync();`（**fire-and-forget**）。

### 4.2 缓存策略一览

**【事实】**

| 层 | 位置 | 键 | 失效/上限 |
| :-- | :-- | :-- | :-- |
| 磁盘封面文件 | `provider.GetCacheDirectory()` | 歌曲信息 + 扩展名 | 用户手动清（未见容量上限） |
| URL 字符串内存缓存 | `AlbumArtSearchService._albumArtUrlCache` | `source\|size\|artist\|album\|title` | >1000 条全清 |
| 模糊背景 RT | `CoverBackgroundRenderer._cachedLayer` | 当前 bitmap + 缩放比 | 换图/改模糊量时重建 |
| 旧图（交叉淡化用） | `CoverBackgroundRenderer._previousBitmap` | — | 淡出完成即 `Dispose()` |
| 解码后位图 | **无跨歌曲缓存** | — | 每次换图重新 decode |

### 4.3 解码尺寸

**【事实】** `CanvasBitmap.LoadAsync(Canvas, localMemoryStream)` **没有任何 decode-size 参数**，即按原始分辨率解码（`:1872`）。

> **【推断】** 这是性能隐患：SMTC 缩略图通常 300–1000px，但如果上游是本地曲库的高清封面（2000px+），每次切歌都会全量解码 + 全量上传显存。**C++ 侧务必做 decode-time 降采样**（WIC `IWICBitmapScaler` 或 `ID2D1DeviceContext::CreateBitmapFromWicBitmap` 前先缩到目标像素尺寸，目标 ≈ 屏幕对角线像素 × blur 需要的最小尺寸）。

### 4.4 圆角 / 圆形裁剪 / 占位

**【事实】**

- XAML 侧：`APP\Controls\ShadowImage.xaml` —— `Grid` 内 `Image` + 一个空 `Border` 挂 `ThemeShadow`，`CornerRadiusAmount` / `ShadowAmount` 两个 int DP 控制圆角与阴影强度。
- 封面区遮罩：`APP\Views\NowPlayingPage.xaml` 的 `AlbumArtContainer` 用 `CommunityToolkit.Labs.WinUI.OpacityMaskView` 做渐变遮罩（`:56-109`）。
- Win2D 侧：**没有专门的圆角裁剪**。背景封面是"放大 + 高斯模糊 + 旋转"，本身不需要圆角；真正的裁剪只出现在逐字特效（`CropEffect{ BorderMode = Hard }`，`Models\Lyrics\RenderLyricsChar.cs:11-12`）。
- 占位图：`AlbumArtBytes == null` 时 `SetCoverBitmap(null)`（`NowPlayingCanvas.xaml.cs:1856`），即**渲染器自己处理空态**（`CoverBackgroundRenderer.Update` 里没有 bitmap 就不画），而不是加载一张 placeholder 图片。

> **【推断】** "无占位图 + 无圆角裁剪" 是刻意的：桌面歌词的全屏背景要铺满，圆角留给 XAML 侧的小封面控件（`ShadowImage` 的 `CornerRadiusAmount`），职责分离得很干净。

### 4.5 交叉淡化与**快速切歌竞态**

**【事实】** 存在**两套**独立的交叉淡化：

1. **XAML 侧**（小封面/卡片）：`ImageSwitcher.xaml.cs:82-124`。两个 `ShadowImage` 叠放（`LastAlbumArtImage` / `AlbumArtImage`）；`Crossfade` 模式下把旧图的 `Source` 指向新图、`OpacityTransition = new ScalarTransition{Duration}`，新图 `Opacity 0 → 1`；`Slide` 模式额外用 `Vector3Transition` 平移 `ActualWidth`。
2. **Win2D 侧**（全屏背景）：`CoverBackgroundRenderer.SetCoverBitmap`（`:81-137`）。`_previousBitmap = _currentBitmap` 双缓冲 + `ValueTransition<double>(1.0, Linear, 0.7s)`，新图到来 `JumpTo(0)` + `Start(1)`；淡出完成后 `Update` 里检测 `Value >= 1.0` 才 `Dispose` 旧图。

**【事实】** 竞态防护**只有三层，且都不针对"乱序返回"**：

- 上游 `GsmtcService` 的 `Debouncer`（元数据 1000ms）合并抖动；
- `AlbumArtBytes` 是单值属性，只保留最后一次赋值；
- `CoverBackgroundRenderer` 用 `_previousBitmap` 保底，不会出现"新旧同时消失"的闪白。

**【事实】** **没有** per-request 的 `CancellationToken` / 世代号传递到 UI：`Receive(AlbumArtBytesChangedMessage)` 直接 `_ = ReloadCoverBackgroundResourcesAsync()`，两个并发解码各自完成时都会调 `SetCoverBitmap`，最终**后完成者胜出**（而非后发起者胜出）。

> **【推断】** 快速连续切歌（尤其在网络封面源慢的情况下）仍可能出现"旧图盖新图"——因为 `CanvasBitmap.LoadAsync` 是异步且无取消。这是本仓库在封面管线上的**真实缺陷**，不是"已解决问题"。
>
> **C++ 侧推荐做法**（比它更严格）：每次换歌 `++g_coverGeneration`，解码任务带回 `generation`；完成后 `if (gen != g_coverGeneration) { discard; return; }` 才提交到渲染线程。配合 `IWICBitmapSource` 的降采样，整个链路可在 1 帧内完成判断。

---

## 5. 透明 / 模糊 / 材质

### 5.1 用了哪些 API（**关键：没有 SWCA，没有 DWM 调用**）

**【事实】** 全仓 grep 无命中：`SetWindowCompositionAttribute`、`DwmSetWindowAttribute`、`DwmExtendFrameIntoClientArea`、`ACCENT_POLICY`。

**【事实】** 材质唯一入口 `APP\Extensions\WindowExtensions.cs:31-39`：

```csharp
window.SystemBackdrop = backdropType switch {
    None => null, Mica => new MicaBackdrop{...}, MicaAlt => new MicaBackdrop{Kind=BaseAlt},
    DesktopAcrylic => new DesktopAcrylicBackdrop(), Transparent => new TransparentTintBackdrop(), ... };
```

随后 `titleBar.ExtendsContentIntoTitleBar = true`、`window.SetTitleBarBackgroundColors(Colors.Transparent)`（`:44-48`）。

**【未验证】** `TransparentTintBackdrop` 在全仓**没有定义**，来自 WinUIEx 2.9.3。本机无 NuGet 缓存、无法联网核对其内部实现，因此只能推断其语义为"启用系统 backdrop 管线但 tint 完全透明"（即窗口背景由应用自绘决定）。

**【事实】** 实际使用：5 个窗口全部 `BackdropType.Transparent`（`NowPlayingWindow.xaml.cs:94`、`NowPlayingToastWindow.xaml.cs:36`、`LyricsWindowSwitchWindow.xaml.cs:38`、`ToastOverlayWindow.xaml.cs:32`、`SystemTrayWindow.xaml.cs:13`）。`Views\NowPlayingWindow.xaml` 根 `Grid` **不设 Background**（全透明）。

**【事实】** Acrylic 只出现在设置面板类控件里：`{ThemeResource AcrylicBackgroundFillColorBaseBrush}` / `AcrylicInAppFillColorDefaultBrush` / `media:AcrylicBrush`——`FloatSidePanel.xaml:76`、`NowPlayingBar.xaml:56,104`、`LyricsWindowSwitchControl.xaml:30`、`LayoutPreviewControl.xaml:16`、`StoryPageSummary.xaml:29`、`AboutControl.xaml:38`、`DemoWindowGrid.xaml`。

### 5.2 各形态可用性

| 形态 | 系统材质 | 实际做法 | 原因（【推断】） |
| :-- | :-- | :-- | :-- |
| 桌面浮窗（普通） | 可用 | Transparent + 自绘模糊 | 歌词要压在任意桌面上，系统 Acrylic 的 tint/噪声会污染 |
| 壁纸层（WorkerW） | **不可用** | 无材质，纯自绘 | 作为 WorkerW 的子窗口，系统 backdrop 不生效（宿主不是顶层窗口） |
| 任务栏内嵌 | **不可用** | 无材质，纯自绘 | 同上，`WS_CHILD` 子窗口 |
| Dock / 工作区 | 可用但不用 | 自绘 | 需要与任务栏视觉一致（它自己画背景与圆角） |
| 设置/曲库/搜索 | 可用 | `DesktopAcrylic` | 常规工具窗口，跟随系统风格 |
| 全屏 | 可用但无意义 | 自绘 | 铺满屏幕 |

### 5.3 自绘模糊的实现（**最值得迁移的性能技巧**）

**【事实】** `APP\Renderer\CoverBackgroundRenderer.cs`（292 行）：

- 字段 `_blurAmount = 100`（默认模糊半径）、`Speed`（旋转速度，默认 100）、`Opacity`。
- `EnsureCachedLayer`（`:196-256`）：
  1. 计算缩放比，把封面**放大到覆盖屏幕**（旋转时用对角线长度，否则 `max(scaleX, scaleY)`）；
  2. 建一个与"放大后图片"同尺寸的 `CanvasRenderTarget`；
  3. `Transform2DEffect{ TransformMatrix = Matrix3x2.CreateScale(scale) }` → `GaussianBlurEffect{ BlurAmount, BorderMode = Hard }` → `ds.DrawImage(blurEffect)`；
  4. **此后每帧只做旋转 + 透明度绘制**（`:258-291`），不再重算模糊。
- 旋转：`_rotationAngle += (Speed / 100 * 0.6f) * deltaTime.TotalSeconds`（`:123-129`），绘制矩阵 `CreateTranslation(-textureCenter) * CreateRotation(angle) * CreateTranslation(screenCenter)`。

> **【推断】** 这是整个项目最重要的性能决策：**模糊只算一次并缓存到离屏 RT**。全屏高斯模糊在 4K 上单帧可能 5–15ms，每帧算必掉帧；缓存后每帧只剩一次带旋转的位图绘制（<1ms）。
>
> **C++ 侧等价实现**：`ID2D1Effect`（`CLSID_D2D1GaussianBlur`）→ `ID2D1BitmapRenderTarget` / `ID2D1DeviceContext::CreateBitmap` 作为缓存；旋转用 `ID2D1DeviceContext::SetTransform` + `DrawBitmap`。注意缓存要随"窗口尺寸变化 / DPI 变化 / 模糊量变化 / 换图"四种条件失效。

### 5.4 颜色提取算法（封面色 → 主题）

**【事实】** 算法在 `CORE\Helpers\PaletteHelper.cs`（135 行），库为 `SixLabors.ImageSharp 3.1.12` + `Impressionist.Next.Jayfunc 1.0.0`：

| 步骤 | 做法 | 行号 |
| :-- | :-- | :-- |
| 1. 降采样 | `sampleStep = max(1, max(w,h)/64)`，`ProcessPixelRows` 隔行隔列取样，跳过 `A==0` | `:15-43` |
| 2. 量化 | `PaletteGeneratorType` 选 `WuQuantizer` / `WsMeansQuantizer` / `CelebiQuantizer`（默认 Celebi），`Quantize(pixels, count*3)` | `:55-63` |
| 3. 选择 | `HctColorSelector{ ChromaWeight=1.0, ToneWeight=-0.75, PopulationWeight=3.0 }`（CAM16/HCT 色彩空间） | `:74-88` |
| 4. 分组 | `Hct.From(color).Tone >= 25` 归亮色集、`<= 75` 归暗色集；空则回退纯白/纯黑 | 同上 |

即：**最多 64×64 像素采样 → 量化出 3×N 个候选色 → 在 HCT 空间按"彩度/明度/占比"加权选 4 个 Accent**。

**【事实】** `GsmtcService.AlbumArtUpdater.cs:28-156` 把结果组装成 `NowPlayingPalette`：`UnderlayColor`、`AccentColor1-4`、`ThemeType`、`NonCurrentLineFillColor`、`SpectrumColor`、`PlayedCurrentLineFillColor`、`UnplayedCurrentLineFillColor`、`PlayedTextStrokeColor`、`UnplayedTextStrokeColor`（描边色统一 `WithBrightness(0.7)`）；再按 `LyricsFontColorType.{AdaptiveGrayed, AdaptiveColored, Custom}` 分支取值。

**【事实】** 文字可读性兜底在 `CORE\Helpers\ColorHelper.cs`：

- `GetElementThemeFromBackgroundColor`：YIQ `(R*299+G*587+B*114)/1000 >= 128` → Light，否则 Dark（`:17-24`）。
- `GetForegroundColor`：转 HSL；背景亮（`l>=0.7`）→ 前景 `L=0.35`；背景暗（`l<=0.3`）→ `L=0.75`；否则 `±0.35`；饱和度 `+0.2` 上限 1（`:26-48`）。
- `GetInterpolatedColor(progress, from, to)`：ARGB 线性插值（`:50-58`）。
- `GetAccentColor(IntPtr hwnd, WindowPixelSampleMode mode)` → 委托 `ISystemUIProvider` 做屏幕取色（用途：`IsAdaptToEnvironment`）。

**【事实】** 环境取色触发：`NowPlayingWindow` 用 `AsyncPoller` 周期调 `ColorHelper.GetAccentColor(hwnd, EnvironmentSampleMode)` → 经 `_albumArtThemeColorsDebounder` → `_gsmtcService.CalculateAlbumArtThemeColorsAsync(status, accent)` → 写 `LyricsWindowStatus.WindowPalette` 并设 `RootGrid.RequestedTheme`（`NowPlayingWindow.xaml.cs:239-265,462-483`）。

> **【推断】** 之所以"屏幕取色"和"封面色"二选一（`IsAdaptToEnvironment` / `IsAdaptToAlbumArt`），是因为壁纸层/任务栏形态下窗口背景不是自己的封面，而是别人的桌面/任务栏——**取色对象必须跟着宿主形态变**。C++ 侧要注意：屏幕取色在 Wallpaper 形态下采样到的是"自己画的内容"，会形成自反馈（它通过调节采样区域 `WindowEdge` 规避）。

---

## 6. 动画体系

### 6.1 三层动画栈

**【事实】** 项目里同时存在三套动画机制，职责清晰：

| 层 | 机制 | 用途 | 证据 |
| :-- | :-- | :-- | :-- |
| 数学层 | `ValueTransition<T>`（自研，帧驱动） | 所有歌词行/字/颜色的过渡、滚动、呼吸 | `CORE\Helpers\ValueTransition.cs`（302 行） |
| 画布层 | Win2D `CanvasAnimatedControl` | 全屏背景、歌词、频谱、粒子 | `APP\Controls\NowPlayingCanvas.xaml` |
| XAML 层 | 隐式过渡 `ScalarTransition` / `Vector3Transition` / `OpacityTransition` / `BringIntoView` | 小控件淡入淡出、卡片滚动 | `ImageSwitcher.xaml.cs:82-124`、`LyricsCard.cs:250-278` |

**【事实】** `ValueTransition<T>` 的设计要点：

- 关键帧队列 `Queue<Keyframe<T>>`；`Start(params Keyframe<T>[])` 显式时长，或 `Start(params T[])` 按 `DurationSeconds` 均分（`:114-172`）。
- `Update(TimeSpan elapsedTime)` 用 `while (timeStep > 0 && IsTransitioning)` 处理"单帧跨多段"，段末把溢出时间留给下一段（`:262-298`）——**这就是低帧率下动画不拖尾的关键**。
- 内建临界阻尼弹簧（仅 `T==double`）：`omega = 7.0 / max(0.01, _stepDuration)`，`decay = exp(-omega*seconds)`，`newValue = target + (displacement + coefficient*seconds)*decay`，注释注明移植自 Johnwikix/original-sound-hq-player（`:213-259`）。
- 缓动：`EasingType{Sine,Quad,Cubic,Quart,Quint,Expo,Circle,Back,Elastic,Bounce,SmoothStep,Linear}` × `EaseMode{In,Out,InOut}`（`CORE\Helpers\EasingHelper.cs`）。

### 6.2 帧循环与帧率

**【事实】** `APP\Controls\NowPlayingCanvas.xaml`（22 行）：

```xml
<canvas:CanvasAnimatedControl TargetElapsedTime="{x:Bind LyricsWindowStatus.FPS, Converter={StaticResource FPSToTimeSpanConverter}}" />
```

- 可选帧率：`Hz60/75/120/144/165/170/180/240/360/480`（`CORE\Enums\FPS.cs`，枚举值即整数 Hz）。
- `Canvas_Update`（`:577-858`）是**每帧唯一的状态推进点**，`Canvas_Draw`（`:455-575`）只读状态、只画。顺序：
  1. 各 `ValueTransition.Update(elapsedTime)`（`:590-602`）
  2. `UpdatePlaybackState(elapsedTime)`（`:604`）
  3. 间隙行处理 → `TriggerRelayout()`
  4. `LyricsSynchronizer.GetCurrentLineIndex` 算当前行（`:620-624`）
  5. 目标滚动 `CalculateTargetScrollOffset` + `_canvasScrollTransition.Start/JumpTo`（`:640-663`）
  6. 可见行范围 `CalculateVisibleRange`（`:683-689`）
  7. `_animator.UpdateLines(..., animatorStartIndex..EndIndex, ...)`（`:735-755`，**只更新可见区间**，鼠标滚动时才扩到全量）
  8. 各背景 Renderer `Update`（`:778-838`）→ `_lyricsRenderer.Update`（`:840-857`）

> **【推断】** "只更新可见行"是它能在 480Hz 设置下不炸 CPU 的核心：可见行通常 5–9 行，即每帧只推进 5–9 组 `ValueTransition`（每组十几个通道）。

**【事实】** 暂停/恢复：

- 显示器关闭 → `Canvas.Paused = !isDisplayOn`（`:357`），来源 `IMonitorProvider.DisplayStatusChanged`（`MonitorHook` 的 `PBT_POWERSETTINGCHANGE`）。
- `UserControl_Unloaded`（`:894-935`）：解绑 `Draw/Update/CreateResources` → `Paused = true` → `RemoveFromVisualTree()` → 逐个 `Renderer.Dispose()`、`DisposeRenderLyricsLines()`、`DisposeSpectrumAnalyzer()`、`_spoutHook.Close()`、`Debouncer.Dispose()`。
- **没有**"窗口不可见即暂停"的逻辑（【推断】依赖 XAML 卸载路径；壁纸锁定态窗口始终可见，不构成问题）。
- 资源重建：`Canvas_CreateResources`（`:860-884`）在设备丢失/重建时重新 `LoadResources()`（fluid/snow/fog/raindrop）、重置壁纸与频谱、`InitSpoutHook()`。

### 6.3 行过渡：Apple Music 风格的"距离因子 + 指数错峰延迟"（**算法核心，强烈建议迁移**）

**【事实】** 全部逻辑在 `CORE\Helpers\Lyrics\LyricsAnimator.cs`（543 行），每帧对 `[startIndex-1, endIndex+1]` 的行执行：

**① 距离因子**（`:126-138`）：

```
distanceFromPlayingLine = |line.TopLeft.Y − playingLine.TopLeft.Y|   (竖排用 X)
distanceFactor = clamp(distance / spaceBefore_or_After, 0, 1)
spaceBefore = 可见高 × playingLineTopOffsetFactor
spaceAfter  = 可见高 × (1 − playingLineTopOffsetFactor)
```

**② 时长插值**（`:149-151`）：

```
scrollDuration = canvasTransDuration
               + (1 − factor) × topExtraDuration
               + factor      × bottomExtraDuration
```

其中 `factor = visibleIndex / (endIndex − startIndex)`（`0` 在顶部、`1` 在底部），把"顶部行慢、底部行快"的差异化时长平滑混合。

**③ 指数错峰延迟**（`:156-169`，注释明确写明移植自 `original-sound-hq-player`）：

```
budget = min(0.4, max(0, scrollDuration) × 0.75)
staggerDelay = budget × (1 − exp(−visibleIndex × scrollBottomDelay / budget))
scrollDelay  = baseDelay(=scrollTopDelay) + staggerDelay
```

**④ 每条属性独立设 duration/delay 后 Start**（`:171-271`）：

| 属性 | 目标值 | 备注 |
| :-- | :-- | :-- |
| `BlurAmountTransition` | `5 × distanceFactor`（未播放） | 关闭模糊则 0 |
| `ScaleTransition` | 播放行 `1.0`，其他 `1.0 − distanceFactor×(1.0−0.75)` | 基础缩放 `0.75` |
| `PlayedPrimaryOpacityTransition` | 播放行 `1.0`，其他 `(1−distanceFactor)×基础不透明度` | 由 `IsLyricsFadeOutEffectEnabled` 控制 |
| `UnplayedPrimaryOpacityTransition` | 播放行 `原始不透明度` | 卡拉 OK 双色叠加用 |
| `Tertiary/SecondaryOpacityTransition` | 音译/翻译 | 开关切换时单独短过渡接管 |
| `PlayedFill/UnplayedFill/Stroke` 颜色 | `NowPlayingPalette` 对应项 | 颜色也走同样的 delay |
| `AngleTransition` | `fanAngleRad × distanceFactor × (i>playing ? 1 : −1)` | 扇形歌词 |
| `OffsetTransition` | 目标滚动偏移 | `EasingType.Spring` 时 `IsSpring = true` |

**⑤ 呼吸权重防跳变**（`:471-482`）：`BreathingWeightTransition` 在行开始播放时 0.35s 淡入、结束时 0.5s 淡出，避免"呼吸缩放"突然开始/停止。

> **【推断】** 这套设计的本质是：**同一时刻有 8–10 条属性在动，但它们共享同一个 `scrollDuration` 与 `scrollDelay`**，所以视觉上像"一整行在平滑迁移"，而不是"十个属性各自乱动"。C++ 侧只要把 `SetDuration/SetDelay/Start` 三件套实现好，其余是纯数据。

### 6.4 逐字 / 逐音节卡拉 OK（**核心技术，必须迁移**）

**【事实】** 实现分"烘焙蒙版"与"渐变填充"两半：

**A. 文字烘焙成白色蒙版**（`APP\Models\Lyrics\RenderLyricsLine.cs:217-272`）：

```csharp
CachedFill = new CanvasCommandList(resourceCreator);   // 白色填充文字
CachedStroke = new CanvasCommandList(resourceCreator); // 白色描边（DrawGeometry + roundStrokeStyle）
```

- 填充用 `DrawTextLayout` 画纯白文字；描边用 `CanvasGeometry.CreateText(layout)` + `DrawGeometry(..., strokeWidth, roundStyle)`。
- 蒙版再包一层 `TintEffect` 给"未播放态"整体换色，`CompositeEffect{Sources={StrokeTint, FillTint}, Mode=SourceOver}` 合成（`:257-262`）。
- 每个字符的包围盒来自 `PrimaryTextLayout.GetCharacterRegions(i, 1)`，并 `Extend(strokeWidth…)` 留出描边余量；每个字的起止时间由**音节时长均分**：`avgCharDuration = syllable.DurationMs / syllable.Length`（`:177-215`）。

**B. 4 停渐变做"已播/未播"硬边界**（`APP\Renderer\LyricsRenderer\LyricsLineRendererBase.cs:169-193`）：

```
stops[0] = 0                    已播色
stops[1] = progressInRegion     已播色      ← 硬边界在这
stops[2] = progress + 1/charCount × 0.5 × firstCharProgress   未播色
stops[3] = 1 + fade             未播色
```

渐变（横排 `CanvasLinearGradientBrush` 水平方向 / 竖排垂直方向）画进 `CanvasCommandList`，再赋给 `region.FinalFillEffect.Source`：

```csharp
FinalFillEffect = new AlphaMaskEffect { AlphaMask = cachedFill };   // RenderLyricsRegion.cs:12
```

`FinalStrokeEffect` 同理，最后 `CompositeEffect{SourceOver}` 把"描边在下、填充在上"合成（`RenderLyricsRegion.cs:17-21`）。

> **【推断】** 为什么不用"画两遍文字、用裁剪区域分段"？因为**文字几何（含抗锯齿、字距、连字）画多遍会有细微不一致**，而"一次烘焙 + 渐变蒙版"保证已播/未播两色完全吻合。这是本报告认为最值得照搬的设计。
>
> **C++ 等价**：`IDWriteTextLayout::Draw` 到 `ID2D1BitmapRenderTarget`/`ID2D1CommandList` 得到白色蒙版 → `ID2D1Effect`(CLSID_D2D1_ALPHA_MASK) 或 `D2D1_COMPOSITE_MODE_SOURCE_IN` + 渐变画刷；描边走 `IDWriteTextLayout` 的 `D2D1_DRAW_TEXT_OPTIONS`（无内置描边）→ 实际要用 `IDWriteFontFace::GetGlyphRunOutline` 拿 `ID2D1PathGeometry` 再 `DrawGeometry`（这正是 Win2D `CanvasGeometry.CreateText` 的底层）。

**C. 逐字特效分支**（`:223-266`）：若开启 `IsLyricsFloatAnimationEnabled / IsLyricsGlowEffectEnabled / IsLyricsScaleEffectEnabled`，改为逐字 `DrawSingleCharacter`：用 `ds.DrawImage(source, destCharRect, sourceCharRect)` 单字裁剪缩放；发光时把 `renderChar.Crop.SourceRectangle` 设为已播区域、调 `Glow.BlurAmount`，先画放大一圈的 glow 再画本体。

### 6.5 其它视觉效果

**【事实】**

- **3D 歌词**：`LyricsRenderer.Draw` 若 `Is3DLyricsEnabled`，先画到 `CanvasCommandList`，再用 `EffectRendererBase.DrawWithParallax` → `Transform3DEffect{TransformMatrix}`（`Renderer\EffectRendererBase.cs:48-97`）。矩阵是 `Translation(-center) × rotX × rotY × rotZ × Perspective(M34=1/depth) × Translation(center) × parallax`，`depth` 默认 800。
- **视差/鼠标跟随**：`ParallaxTiltControl`（`APP\Controls\ParallaxTiltControl.xaml.cs`）+ 上述矩阵。
- **边缘羽化**：`ds.CreateLayer(_edgeFadeMaskRenderer.Brush)`（`LyricsRenderer.cs:84-96`），`EdgeFadeMaskRenderer.cs`（9.5K）。
- **呼吸（bass 驱动）**：`EffectRendererBase.UpdateBreathing(bassEnergy, intensity)`，上升 `cur += (target−cur)*0.2`、下降 `cur *= 0.05` 的非对称一阶低通（`:17-41`）。
- **背景特效**：`FluidBackgroundRenderer` / `FogRenderer` / `RaindropRenderer` / `SnowRenderer` / `DesktopWallpaperBackgroundRenderer` / `PureColorBackgroundRenderer`，其中 4 个带 ComputeSharp HLSL 自定义效果（`Shaders\{FluidBackground,Fog,Raindrop,Snow}Effect.cs`）。
- **语义粒子**：`SemanticEffectsRenderer.cs`（16K，`SemanticParticle` / `SemanticEffectRule` / `PendingSemanticEffect`）——按歌词内容触发粒子。
- **间隙圆点**：`DrawGapIndicator`（`LyricsRenderer.cs:257-316`），无歌词段画 3 个呼吸圆点。
- **hover/press 高亮**：`LineHighlightAnimation` + `FillRoundedRectangle(..., 8, 8, white)`，`HoverHighlightAlpha=16`/`PressHighlightAlpha=32`，`Scale 1.10`/`1.05`（`LyricsRenderer.cs:367-404`）。

**【事实】** 频谱：`APP\Providers\SpectrumAnalyzerProvider.cs` —— `NAudio` 的 `SafeWasapiLoopbackCapture`（系统混音回环），`_fftLength = 2048`，Hamming 窗（`0.54 − 0.46·cos(...)`），`CurrentBassEnergy`、`SmoothSpectrum`、`BarCount/Sensitivity/DelayMs`；带 `Queue<(float Bass, float[] Spectrum, DateTime Time)>` 做**视觉延迟**（让动效滞后于音频，观感更"跟拍"）。

### 6.6 调试手段（可直接借鉴）

**【事实】** `ShowDebugOverlay`（`NowPlayingCanvas.xaml.cs:517-574`）直接在全屏画布上画 FPS、渲染位置、当前行索引、可见范围、时间戳。C++ 侧建议照做——D2D 里画几行 `DrawText` 的成本可忽略，但能省掉大量抓帧调试。

---

## 7. 歌词卡片（Lyrics Card）

### 7.1 架构：**与 Win2D 歌词渲染完全独立的第二套实现**

**【事实】** `APP\Controls\LyricsCard.cs`（285 行，`Control` 子类，`DefaultStyleKey = typeof(LyricsCard)`，`[TemplatePart(Name="PART_LyricsItemsControl", Type=typeof(ItemsControl))]`）：

- 依赖属性：`Title/Artist/CoverAccentColor/CoverImage/OverlayBrush/LyricsLines/IsScrollable/Config(LyricsCardConfig)/LyricsAreaSize/IsAutoScrollEnabled/PlaybackPosition/StyleKey`（`:27-100`）。
- **样式即 XAML Style**：`StyleKey` 变化 → 从 `AppSettings.LyricsCardConfigs` 取 `LyricsCardConfig`（无则 `GetDefaultLyricsCardConfig` 并加入）→ `App.Current.Resources.TryGetValue(styleKey, out style)` → `Style = (Style)style`（`:232-246`）。
- **遮罩渐变配方**：`CoverAccentColor` 变化即动态生成 `LinearGradientBrush(0,0 → 0,1)`：`color.WithAlpha(180) @0` → `RGB/2, alpha 220 @0.6` → `Black @1`（`:216-231`）。
- **装饰性假数据**：模板可直接绑定 `DateLong`（`"dddd, MMMM d"`）、`DateShort`（`"yyyy.MM.dd"`）、`TimeShort/TimeWithSeconds/TimeWithSecondsReply`（`:187-192`）——给"聊天记录/收据"类样式提供时间戳。
- **自动滚动**：`UpdateActiveLine(position)` 线性扫描找最后命中行 → `ScrollToLine(index)` → `_itemsControl.ContainerFromIndex(index)?.StartBringIntoView(new BringIntoViewOptions{ AnimationDesired = true })`（`:250-278`）。**滚动动画交给 XAML 的 BringIntoView，不自己算偏移**。

### 7.2 样式清单

**【事实】** `APP\Styles\` 下约 20 个独立 Style 文件：`LyricsCardCinematicStyle`、`Pod`、`BambooSlips`（竹简）、`Dunhuang`（敦煌）、`Journal`、`StickyNote`、`AncientBook`、`WindowsPhone`、`Cyberpunk`、`CD`、`Receipt`、`RetroMSN`、`RetroQQ`、`Swiss`、`Magazine`、`Ticket`、`Polaroid`、`InkWash`、`Minimal`、`Vinyl`；另有 `Themes\LyricsCard{LINE,Telegram,WhatsApp,QQ,WeChat}Style.xaml`（5 个 IM 聊天风格）。最大的 `LyricsCardRetroQQStyle.xaml` 有 47K。

**【事实】** 默认样式键 `LyricsCardStickyNoteStyle`（`LyricsWindowStatus.cs:243`）。

### 7.3 模板结构（以 Minimal 为例）

**【事实】** `APP\Themes\LyricsCardMinimalStyle.xaml`（122 行）：

```
ControlTemplate 根 Grid（Width=450, Height=TemplateBinding LyricsAreaSize, MinHeight=600）
├─ ScrollViewer（隐藏滚动条）
│   └─ ItemsControl x:Name="PART_LyricsItemsControl"
│        ItemsSource = {Binding LyricsLines, RelativeSource=TemplatedParent}
│        DataTemplate = 主行 TextBlock{Text} + 副行 TextBlock{SecondaryText}
└─ 底部 Grid
     ├─ Image 60×60（封面）
     ├─ 标题 / 艺术家 TextBlock（MaxLines + TextTrimming）
     └─ 角标 "BetterLyrics"
```

### 7.4 导出流程

**【事实】** `APP\Views\LyricsSharePage.xaml.cs`（187 行）：

1. `RenderToStreamAsync(UIElement, double scaleFactor = 4.0)`：`new RenderTargetBitmap()` → `await RenderAsync(element, ActualWidth*scale, ActualHeight*scale)` → `GetPixelsAsync()` → `BitmapEncoder.CreateAsync(PngEncoderId)` → `SetPixelData(Bgra8, Premultiplied, w, h, 96, 96, pixels)` → `FlushAsync()`（`:152-179`）。
2. 保存：`SetPreviewModeAsync(true)`（左右栏宽度设 0、`PreviewCardContainer.Stretch = UniformToFill`、`UpdateLayout()`、等一个 `Time.AnimationDuration`）→ 渲染（`scaleFactor = ImageQualitySlider.Value/100*4`）→ `PickSaveFileAsync` PNG → 复制流（`:62-99`）。
3. 复制到剪贴板：`DataPackage.SetBitmap(RandomAccessStreamReference.CreateFromStream(memoryStream))`（`:101-127`）。
4. 文件名：`BetterLyrics_{StyleKey}_{yyyyMMdd_HHmmss_fff}.png`。
5. 行筛选：`LyricsSharePageViewModel`（`CORE\ViewModels`，11.8K）的 `UpdateSelectedLyrics`——用户勾选哪些行进卡片。

> **【推断】** "预览模式"（把编辑区宽度归零）是为了让 `RenderTargetBitmap` 抓到纯净布局。C++ 侧没有 `RenderTargetBitmap`，等价物是：**用同一份布局代码画到 `ID2D1BitmapRenderTarget` / WIC 位图**，再 `IWICBitmapEncoder` 存 PNG。关键前提是"屏幕渲染"与"导出渲染"共用一套排版函数——这正是本项目把卡片做成 `Control` 的好处（两处复用同一模板）。

### 7.5 可借鉴的排版思路（【推断】）

| 思路 | 做法 | 迁移价值 |
| :-- | :-- | :-- |
| 样式与数据分离 | 20+ 套视觉全在 XAML Style 里，C# 只有 12 个 DP | 高——C++ 可做成"样式描述结构体 + 布局函数"表驱动 |
| 封面色 → 遮罩渐变 | 三段固定配方（180α 原色 → 220α 半亮 → 纯黑） | 高——三行代码，观感提升明显 |
| 装饰性假数据 | 时间戳/角标由模板绑定，不依赖真实播放状态 | 中——"截图分享"场景必备 |
| 滚动交给框架 | `StartBringIntoView(AnimationDesired: true)` | 低（C++ 需自己写 `ScrollViewer` 等价物，建议直接算偏移 + 弹簧） |
| 导出×4 超采样 | `scaleFactor=4` + 96 DPI | 高——D2D 里就是放大 `SetTransform` 后画一次 |

---

## 8. 许可证与传染性边界

### 8.1 事实

**【事实】**

- 仓库根 `LICENSE` = **GNU GPL Version 3**（首行 `GNU GENERAL PUBLIC LICENSE / Version 3, 29 June 2007`）。
- `README.md` / `README.CN.md` 均写明 "licensed under the GNU General Public License v3.0"。
- `SDK\BetterLyrics.Sdk.csproj` 的 `PackageLicenseExpression` 是 **`GPL-3.0-or-later`**（"或更高版本"）。
- README 末尾：`© 2025-2026 The BetterLyrics Contributors. All rights reserved.` + `All third-party resources belong to their respective owners.`
- README 有显式的 **"Inspired By"** 小节，标注了各参考项目的许可属性（`FOSS` / `Prop` / `Paid`）：FluentFlyout、refined-now-playing-netease、Lyricify-App、Salt Player for Windows、MyToolBar；并注明 "design inspiration only"。
- 仓库内捆绑字体：`APP\Assets\Fonts\SegoeFluentIcons.ttf`、`SloganCNFont.ttf`、`SloganENFont.ttf`。

**【事实】** `LICENSE` 文件本身是 GPLv3 纯文本，没有额外的"例外条款"（如 linking exception）或附加限制。

> **【未验证】** `GPL-3.0-or-later`（csproj）与 `GPL-3.0`（README/LICENSE 文本）存在表述不一致：GPLv3 文本第 9 节允许"或更高版本"仅在程序声明了 "any later version" 时适用。本仓库未在源文件头或 COPYING 声明中看到该措辞，因此**最保守的解读是按 GPLv3-only 处理**。

### 8.2 GPLv3 对"只借鉴设计思想、独立写 C++"意味着什么（【推断】+ 一般版权法理，非法律意见）

**核心区分：思想（idea）vs 表达（expression）。**

| 对象 | 是否受版权保护 | 借鉴是否触发 GPL | 说明 |
| :-- | :-- | :-- | :-- |
| 算法/公式（如 §6.3 的指数错峰延迟、§5.4 的 HCT 加权选择） | 否（思想/数学方法） | **不触发** | 你按公式重写实现，不构成复制 |
| 数据结构、接口签名、文件格式（LRC/QRC/TTML） | 否 | 不触发 | 接口不受版权保护（美欧司法实践） |
| 架构与分层（Provider/Hook/Renderer） | 否（思想） | 不触发 | 但"照抄文件树 + 类名 + 注释"会滑向表达层 |
| **逐行翻译的 C# 代码** | 是（表达） | **触发** | 机器翻译/逐行改写 = 衍生作品，你的组件必须 GPLv3 且提供源码 |
| **XAML Style / 模板（20 套歌词卡片）** | 是（表达 + 可能的设计专利/商标） | **触发** | 复制 XAML 或"像素级复刻 + 同一命名"风险高 |
| **字体文件**（`SloganCN/EN`、`SegoeFluentIcons`） | 是（字体软件受版权；字形可能另有设计权） | 触发（且字体自身许可可能禁止再分发） | **Segoe Fluent Icons 是微软资产**，不应随你的组件分发 |
| 图片/图标/Logo | 是 | 触发 | 不要复制 `Assets\**` |
| 项目名 "BetterLyrics" / Logo | 商标 | 不适用 GPL，但**商标侵权**风险 | 不要在组件名/UI 里使用 |

**判断"是否衍生"的实践标准（【推断】）**：

1. **代码可追溯性**：如果你能指出"这一行对应原项目第 N 行"，就是衍生。
2. **结构同构性**：类名、方法名、私有字段名、注释、异常消息逐一同构 → 高度可疑（这些是最容易被认定为"表达"的部分）。
3. **注释与常量**：连魔法数字（如 `0.75`、`0.4`、`2.5s`、`800`、`blur=100`）都一模一样，属于"表达痕迹"。

### 8.3 传染性风险清单

| 行为 | 风险 | 结论 |
| :-- | :-- | :-- |
| 抄一段 C# 逻辑翻译成 C++ | **高**：衍生作品 → 你的整个组件需 GPLv3 | 禁止 |
| 照抄 XAML Style / 卡片模板 | **高**：表达复制 | 禁止 |
| 复制字体 / 图标 / 图片 | **高**：GPL + 字体自身许可双重风险 | 禁止 |
| 使用 `BetterLyrics` 名称或 Logo | 中：商标 | 禁止 |
| 读代码后按"公式/流程"重写，命名与结构自定 | **低**：思想借鉴 | 允许 |
| 引用其文档中的参数（如 0.35/0.5 秒呼吸淡入淡出） | 低：数值本身不受保护 | 允许（建议注明来源） |
| 链接 GPL 的 NuGet 包（如 `Lyricify.Lyrics.Helper`？） | 中：**需逐个核对包许可** | 【未验证】必须自查 |
| 在 GPL 组件里链接 foobar2000 SDK | 中：foobar2000 SDK 许可与 GPL 兼容性需自查 | 【未验证】必须自查 |

### 8.4 建议的操作规程（【推断】，工程建议）

1. **Clean-room 两段式**：一个人只读源码写"行为规格"（纯文字：输入/输出/时序/参数），另一个人只看规格写 C++。规格文档里不出现原项目的标识符。
2. **保留出处**：在你的 `NOTICE`/文档里写"设计参考 BetterLyrics (GPLv3)，算法思想借鉴，代码独立实现"——这不改变许可义务，但能证明非复制。
3. **不复制任何 `Assets\**`**：图标用自己画的或 MIT 图标集；字体用系统自带（`Segoe UI`）或 OFL 字体。
4. **不复制 XAML**：20 套卡片样式如果要复刻"氛围"，用"配色 + 版式规则"重新设计（例如"竹简"= 竖向排列 + 竹节分隔线 + 米色纸纹，这些是通用视觉语言）。
5. **依赖审计**：把 `refs` 里用到的库列成表，逐个确认许可（`ImageSharp` 是 Six Labors Split License，商用需注意；`NAudio` 是 MIT；`Win2D` 是 MIT）。

---

## 9. 结论表：可迁移 vs 必须换实现

### 9.1 可迁移（Win32 + Direct2D 可直接实现，**建议照做**）

| 技术点 | BetterLyrics 位置 | C++ 等价实现 | 迁移价值 |
| :-- | :-- | :-- | :-- |
| 点击穿透 | `WindowManagerProvider.cs:435-457` | `SetWindowLongPtr(GWL_EXSTYLE, WS_EX_LAYERED\|WS_EX_TRANSPARENT)` | ★★★ |
| 局部可点 | `OverlayInputHelper.cs:27-124` | **改用 `WM_NCHITTEST` 返回 `HTTRANSPARENT`**（比轮询准且省） | ★★★（改进后） |
| AppBar 占位（Dock） | `WindowManagerProvider.cs:545-586` | `SHAppBarMessage(ABM_*)` + `APPBARDATA` | ★★★ |
| 壁纸层 | `WorkerWHook.cs:51-76` | `Progman` + `0x052C` + `WorkerW` + `SetParent` | ★★★ |
| 任务栏内嵌 | `TaskbarHook.cs:102-173,538-544` | `FindWindowEx("Shell_TrayWnd")` + `EnumChildWindows` + `SetParent`（**建议不引 UIA**） | ★★☆（脆弱） |
| 显示器枚举与热插拔 | `MonitorProvider.cs:42-113`、`MonitorHook.cs:19-63` | `EnumDisplayDevices/EnumDisplaySettings` + `WM_DISPLAYCHANGE` + `RegisterPowerSettingNotification` | ★★★ |
| 多屏迁移（3px 容差） | `NowPlayingWindow.xaml.cs:291-315` | 同算法 | ★★★ |
| 窗口位置持久化 | `LyricsWindowStatus.cs` + `:605-692` | 结构体 + JSON（或 foobar2000 cfg） | ★★★ |
| 置顶轮询兜底 | `:324-343` | `SetWindowPos(HWND_TOPMOST)` 定时器 | ★★☆ |
| 程序化关闭语义 | `:151-164`、`:709-726` | 标志位 + `PostMessage(WM_CLOSE)` | ★★★ |
| 帧时钟 + 阈值纠偏 | `NowPlayingCanvas.xaml.cs:1804-1812,2035-2052` | 直接读 `playback_get_position()`，**可简化掉纠偏** | ★★★ |
| `ValueTransition` 关键帧机 | `ValueTransition.cs:114-298` | header-only 模板（含弹簧） | ★★★ |
| 指数错峰延迟公式 | `LyricsAnimator.cs:156-169` | 纯数学 | ★★★ |
| 距离因子 / 时长插值 | `LyricsAnimator.cs:126-151` | 纯数学 | ★★★ |
| 逐字卡拉 OK（白模 + 4 停渐变 + AlphaMask） | `RenderLyricsLine.cs:217-272`、`LyricsLineRendererBase.cs:169-193` | `IDWriteTextLayout` → 位图蒙版 → `ID2D1Effect(ALPHA_MASK)` / `SOURCE_IN` | ★★★ |
| 模糊缓存成 RT | `CoverBackgroundRenderer.cs:196-256` | `ID2D1BitmapRenderTarget` + `CLSID_D2D1GaussianBlur` | ★★★ |
| 封面双缓冲交叉淡化 | `CoverBackgroundRenderer.cs:81-137` | 两个位图 + 0.7s 线性 α | ★★★ |
| 调色板（64px 采样 + 量化 + HCT 权重） | `PaletteHelper.cs:15-88` | 自写 Wu/Celebi + HCT（或换 OKLab） | ★★☆（需自实现） |
| YIQ/HSL 文字色兜底 | `ColorHelper.cs:17-48` | 纯数学 | ★★★ |
| 频谱（WASAPI loopback + FFT 2048 + Hamming） | `SpectrumAnalyzerProvider.cs` | `IAudioCaptureClient`（loopback）+ 自写 FFT | ★★☆ |
| 调试叠层 | `NowPlayingCanvas.xaml.cs:517-574` | `ID2D1DeviceContext::DrawText` | ★★★ |
| 去抖 / 只保留最后一次请求 | `Debouncer.cs`、`LatestOnlyTaskRunner.cs` | `std::jthread` + generation counter | ★★★ |

### 9.2 不可迁移 / 必须换实现

| 技术点 | 为什么不能迁 | 必须换成 |
| :-- | :-- | :-- |
| `SystemBackdrop`（Mica/Acrylic/TransparentTint） | WinUI3 专属抽象，内部走 `ICompositorInterop`/DWM，C++ 组件里没有 XAML island | `DwmSetWindowAttribute(DWMWA_SYSTEMBACKDROP_TYPE)`（Win11 22H2+）、`SetWindowCompositionAttribute(ACCENT_ENABLE_ACRYLICBLURBEHIND)`（兼容旧版），或**直接自绘**（推荐，见 §5.3） |
| Win2D `CanvasAnimatedControl` | 绑定 XAML 的 `Update/Draw` 双回调与资源生命周期 | 自建渲染循环：`CreateSwapChainForHwnd` + `D3D11` + `ID2D1DeviceContext`，或 `ID2D1HwndRenderTarget` + `WM_TIMER`/`DwmFlush` 节拍 |
| Win2D `CanvasTextLayout` / `CanvasGeometry.CreateText` | 托管封装 | `IDWriteTextLayout` / `IDWriteFontFace::GetGlyphRunOutline` |
| Win2D `CanvasCommandList` / `AlphaMaskEffect` / `CompositeEffect` / `Transform3DEffect` / `CropEffect` / `TintEffect` | 托管效果图 | 同名 D2D 内建效果（`CLSID_D2D1AlphaMask`、`CLSID_D2D1Composite`、`CLSID_D2D1Transform3D`、`CLSID_D2D1Crop`、`CLSID_D2D1Tint`）或自写 shader |
| ComputeSharp.D2D1（C# 写 HLSL） | 依赖 .NET Source Generator | `fxc/dxc` 编译 `.hlsl` → `ID2D1EffectImpl` 注册自定义效果 |
| XAML 隐式过渡（`ScalarTransition`/`Vector3Transition`/`BringIntoView`） | Composition/XAML 专属 | 自写属性过渡（可直接复用 `ValueTransition` 思想）+ 手动滚动偏移 |
| `RenderTargetBitmap` 导出 | XAML 专属 | 画到 `ID2D1BitmapRenderTarget` / WIC `IWICBitmap`，再 `IWICBitmapEncoder` 存 PNG |
| `ItemsControl` + `StyleKey` 样式系统 | XAML 资源字典 | 自建"卡片样式描述表"（字段 + 布局函数指针），或直接用 D2D 画 |
| GSMTC 读取（`GlobalSystemMediaTransportControlsSessionManager`） | 依赖 WinRT（C++/WinRT 可用，但**质量依赖播放器**） | 在 foobar2000 里**直接读宿主**：`playback_control`、`metadb_handle`、`album_art_manager`（更准、更快、无需轮询） |
| `AppWindow` / `WindowNative` | WinUI3 | `SetWindowPos` / `GetWindowLongPtr` |
| FlaUI UIA 找任务栏 | 依赖 UIA COM + 内部类名 | `FindWindowEx`/`EnumChildWindows`，或直接放弃任务栏内嵌 |
| 托盘 `H.NotifyIcon` | WinUI3 | `Shell_NotifyIcon` + 隐藏窗口收 `WM_` 回调 |
| Spout 纹理共享 | 可用，但需 Spout SDK（C++ 原生） | 原生 Spout DX（反而更简单） |

### 9.3 对 foobar2000 组件的特殊提醒（【推断】，需以 SDK 核实）

1. **组件是 DLL，寄生在 foobar2000 进程内**：没有自己的消息循环。所有窗口必须靠 `CreateWindowEx` + 宿主线程的消息泵，或自建线程（`SetParent` 到 playlist view 的宿主窗口更常见）。
2. **进度不需要纠偏**：`playback_control::playback_get_position()` 是即时查询，精度足够；可直接在渲染帧里读，省掉 §3.2 的整套阈值逻辑。
3. **封面不需要网络**：`album_art_manager_v2` 能从文件内嵌/文件夹/网络源取图，且**有缓存**；只在缺图时才需落盘缓存。
4. **窗口不能抢焦点**：`WS_EX_NOACTIVATE` + `SWP_NOACTIVATE`，否则会打断 foobar2000 的键盘操作。
5. **DPI**：宿主可能不是 per-monitor-v2 aware；用 `GetDpiForWindow`（Win10 1607+）而非 `GetDeviceCaps`，并在 `WM_DPICHANGED` 里重建资源。
6. **不要用 CPU 画模糊**：直接 `CLSID_D2D1GaussianBlur`；`ID2D1Effect` 在 D3D11 上跑 shader，代价远低于 `StackBlur` C++ 实现。

---

## 10. 待验证项（本报告未覆盖或有疑问）

| 项 | 原因 | 建议验证方式 |
| :-- | :-- | :-- |
| `TransparentTintBackdrop` 的真实实现 | 来自 WinUIEx，本机无源码/无网络 | 查 WinUIEx 2.9.3 源码或反编译 |
| `Lyricify.Lyrics.Helper` / `Impressionist.Next` 的许可 | 只在 csproj 见版本号 | 查 NuGet 页面 / 包内 LICENSE |
| `GUID_CONSOLE_DISPLAY_STATE` 在所有 Win10 版本的行为 | 只确认代码用了它 | 实机拔插显示器验证 |
| 任务栏内嵌在 Win11 24H2 / 25H2 的类名变化 | 依赖内部 XAML 类名 | 实机 + Spy++ |
| 封面管线"最后完成者胜出"的实际影响 | 未在运行时复现 | 构造慢速封面源 + 快速切歌 |
| GPLv3 与 foobar2000 SDK 许可的兼容性 | 需读 SDK 许可原文 | 读 `refs\sdk` 下 LICENSE |
| HCT 色彩空间在 C++ 侧的最简实现 | 目前用 Impressionist（C#） | 移植 CAM16/HCT 或退化为 OKLab |

---

## 附：文件索引（按主题）

| 主题 | 文件 |
| :-- | :-- |
| 入口 / DI / 单实例 | `APP\Program.cs`、`APP\App.xaml.cs`、`APP\Views\BaseWindow.cs` |
| 窗口与系统能力 | `APP\Providers\WindowManagerProvider.cs`、`Extensions\WindowExtensions.cs` |
| 窗口形态 | `APP\Views\NowPlayingWindow.xaml(.cs)`、`NowPlayingPage.xaml`、`NowPlayingToastWindow.xaml.cs`、`SystemTrayWindow.xaml.cs` |
| Win32 Hook | `APP\Hooks\WorkerWHook.cs`、`TaskbarHook.cs`、`MonitorHook.cs`、`ImeHook.cs` |
| 媒体 | `CORE\Implementations\Services\GsmtcService\GsmtcService*.cs`、`APP\Providers\MediaManagerProvider.cs`、`MediaSessionProvider.cs`、`APP\Services\SmtcService.cs` |
| 封面 | `CORE\Implementations\Services\AlbumArtSearchService.cs`、`Helpers\ImageHelper.cs`、`APP\Controls\ImageSwitcher.xaml(.cs)`、`Renderer\CoverBackgroundRenderer.cs` |
| 颜色 | `CORE\Helpers\PaletteHelper.cs`、`ColorHelper.cs` |
| 动画原语 | `CORE\Helpers\ValueTransition.cs`、`EasingHelper.cs`、`CORE\Helpers\Lyrics\LyricsAnimator.cs` |
| 渲染 | `APP\Controls\NowPlayingCanvas.xaml(.cs)`、`APP\Renderer\**`、`APP\Models\Lyrics\**` |
| 歌词卡片 | `APP\Controls\LyricsCard.cs`、`APP\Styles\LyricsCard*Style.xaml`、`APP\Themes\LyricsCard*Style.xaml`、`APP\Views\LyricsSharePage.xaml.cs` |
| 频谱 | `APP\Providers\SpectrumAnalyzerProvider.cs`、`Renderer\SpectrumRenderer.cs` |
| 许可 | `LICENSE`、`README.md`、`README.CN.md`、`SDK\BetterLyrics.Sdk.csproj`、`APP\Assets\Fonts\**` |