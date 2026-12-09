# 关闭到托盘 Close to Tray

让便携版 foobar2000 变成一个"只在托盘里活着"的播放器：点关闭**不退出**，回托盘；开机用 `/hide` 启动时**只出现托盘图标**，不弹主窗口、不在任务栏留按钮。

- 组件文件名：`foo_closetotray.dll`（显示名 `Close to Tray`）
- 安装包：`dist/foo_closetotray-1.0.0.fb2k-component`
- 适用：foobar2000 x64 2.25 或更新（实测 2.25.10 x64，默认用户界面 DUI + foobox 主题），Windows 11

## 为什么需要它

foobar2000 自带的「参数选项 → 显示 → 默认用户界面 → 后台与通知」里，窗口最小化和关闭是**三选一固定组合**：

1. 最小化到任务栏 / 关闭退出（默认）
2. 最小化隐藏到托盘 / 关闭退出
3. 关闭隐藏到托盘

没有"最小化和关闭都隐藏到托盘"这个组合，而且 `/hide` 命令行开关走的是**最小化**路径，所以即使选了第 2 项，开机自启后窗口还是会以最小化形式落在任务栏。

本组件补上这两点。

## 行为

| 场景 | 结果 |
| --- | --- |
| 点标题栏 ✕ | 窗口隐藏，foobar2000 继续运行，只剩托盘图标 |
| Alt+F4 / 任务栏右键"关闭窗口" | 同上 |
| 启动参数带 `/hide`（或 `-hide`） | 启动后主窗口不显示，只有托盘图标；任务栏无按钮 |
| 点托盘图标 | 窗口恢复（foobar2000 自带行为，隐藏状态下点图标即还原） |
| 主菜单 → 视图 → 关闭到托盘 | 手动切换显示/隐藏；另一项把当前窗口状态写进日志 |
| 文件 → 退出 或托盘右键 → 退出 | 正常退出（不会被拦截） |

组件不创建自己的托盘图标，用的是 DUI 自带的那个，所以托盘里不会出现两个 foobar 图标。

## 实现要点

- 关闭请求不在主窗口的窗口过程里拦截：DUI 会在重新配置框架时把自己的窗口过程装回去、且不链式调用被替换的过程，子类化拿不到消息（实测 `WM_APP+555` 探针一次都没到）。
- 改用 `WH_GETMESSAGE` 钩子装在界面线程上，在消息泵取到消息后、分发前把 `WM_CLOSE`、`WM_SYSCOMMAND/SC_CLOSE`、`WM_NCLBUTTONDOWN/HTCLOSE` 换成 `WM_NULL` 并隐藏窗口。键盘、鼠标点击、任务栏"关闭窗口"都是往队列里投递的，因此全部能拦到（真实主题按钮实测就是 `WM_NCLBUTTONDOWN` + `HTCLOSE`）。
- 启动隐藏：`on_init()` 里检查命令行有没有 `/hide`，有就 `ShowWindow(SW_HIDE)`。`on_init()` 在主窗口创建之后才调用，所以拿得到 `fb2k::get_main_window()`。

## 安装

任选一种：

1. 把 `dist/foo_closetotray-1.0.0.fb2k-component` 拖进 foobar2000 窗口，按提示确认；
2. `File → Preferences → Components → Install...` 选中该文件；
3. 手工：把 `build\out\foo_closetotray.dll` 放到
   `<foobar2000 安装目录>\profile\user-components-x64\foo_closetotray\foo_closetotray.dll`
   （非便携版在 `%APPDATA%\foobar2000-v2\user-components-x64\foo_closetotray\`）。

## 开机自启

自启用注册表 Run 项，带 `/hide`：

```
HKCU\SOFTWARE\Microsoft\Windows\CurrentVersion\Run
  foobar2000 = "D:\foobar2000\foobar2000.exe" /hide
```

命令行设置：

```powershell
Set-ItemProperty -Path 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run' -Name 'foobar2000' `
  -Value '"D:\foobar2000\foobar2000.exe" /hide'
```

取消自启：

```powershell
Remove-ItemProperty -Path 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run' -Name 'foobar2000'
```

## 日志与排错

组件把每次隐藏/显示写进 `<profile>\closetotray.log`（便携版是 `D:\foobar2000\profile\closetotray.log`），每次启动重写：

```
[14:47:33.448] ---- foo_closetotray 1.0.0 start ----
[14:47:33.450] main window hwnd=0000000000180B12 vis=0 iconic=1
[14:47:33.450] message hook installed=1 (thread 26552)
[14:47:33.450] /hide present -> hiding at startup
[14:47:58.708] hide via close request 0x00A1 -> vis=0 iconic=0
```

- `message hook installed=0` → 钩子没装上，关闭拦截不会生效。
- 日志里没有 `hide via close request` 但点 ✕ 后进程退出了 → 说明那次关闭不是通过消息队列来的，需要在 Preferences 里把"关闭"设成"隐藏到系统托盘"兜底。

## 卸载

Components 列表里选中 `Close to Tray` 移除，或删掉 `foo_closetotray` 文件夹；再把上面的 Run 项删掉（或到 设置 → 应用 → 启动 里关掉）即可。

## 构建

```
build\build-closetotray.bat     # -> build\out\foo_closetotray.dll
build\package-closetotray.ps1   # -> dist\foo_closetotray-1.0.0.fb2k-component
```

测试实例：`tools\closetray_verify.ps1` 在 `build\sdkprobe\fb2k-test` 里跑完整流程（/hide 启动、点 ✕、Alt+F4 式关闭、托盘还原）。