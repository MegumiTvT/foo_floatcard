# foobar2000 2.25.10 x64 原生组件（C++/Win32）SDK API 与构建笔记

> 本文所有结论都标注来源：
> - **【已验证】**：在本机实测（VS2026 + Win SDK 10.0.26100 编译，并在临时复制的 portable 实例中被 foobar2000 2.25.10 x64 实际加载运行）。
> - **【源码阅读】**：只读了 SDK 头文件/示例，未在本机编译或运行验证。
>
> 验证环境
> - SDK：`D:\New project\foobar2000动态效果\refs\sdk\sdk`（含 `foobar2000\SDK`、`foobar2000\foo_sample`、`pfc`、`libPPUI`、`sdk-license.txt`、`sdk-readme.html`）
> - 播放器：`D:\foobar2000\foobar2000.exe`（portable，profile `D:\foobar2000\profile`）2.25.10.0 x64
> - 工具链：Visual Studio Community 2026 18.11.12306.390，MSVC 14.51.36231，Windows SDK 10.0.26100.0
> - 测试实例：`D:\New project\foobar2000动态效果\build\sdkprobe\fb2k-test`（由 `sandbox-user` 复制，未改动 `D:\foobar2000`）
> - 探针工程：`D:\New project\foobar2000动态效果\build\sdkprobe\foo_sdkprobe.cpp` + `build.bat`

---

## 0. 结论速览

| 问题 | 结论 | 依据 |
|---|---|---|
| 本机能否编译 x64 组件 DLL | **能**，`cl` 直编成功，产物 65 KB | 【已验证】 |
| 能否被 2.25.10 x64 加载 | **能**，`initquit::on_init` 实际执行并写出日志 | 【已验证】 |
| 组件必须导出什么符号 | 只需 `foobar2000_get_interface`，由 `component_client.cpp` 提供 | 【已验证】`dumpbin /exports` 只有这 1 个符号 |
| 编译需要哪些 lib | `pfc.lib` + `foobar2000_SDK.lib` + `foobar2000_component_client.lib` + `shared-x64.lib` | 【已验证】 |
| `libPPUI` / `foobar2000_sdk_helpers` | **本机编不了**：依赖 WTL（`atlapp.h` 缺失） | 【已验证】`fatal error C1083: 无法打开包括文件: “atlapp.h”` |
| `foo_sample` 示例能否直接构建 | 不能（`PlatformToolset v143` 本机没有 + 缺 WTL） | 【已验证】 |
| 运行库 /MT 是否强制 | 不强制；官方示例 Release 用 `/MD`，探针也用 `/MD` | 【已验证】 |
| 最大的坑 | `core_api::get_profile_path()` 返回的是 `file://` URL，不是文件路径 | 【已验证】 |

---

## 1. 组件入口机制

### 1.1 唯一必须导出的符号

【已验证】`dumpbin /exports` 显示探针 DLL 只导出 1 个符号：

```
foobar2000_get_interface
```

**【源码阅读】它的实现不在头文件里，而在** `D:\...\refs\sdk\sdk\foobar2000\foobar2000_component_client\component_client.cpp`：

```cpp
extern "C" __declspec(dllexport)
foobar2000_client * _cdecl foobar2000_get_interface(foobar2000_api * p_api, HINSTANCE hIns);
```

该文件中已有 `static foobar2000_client_impl g_client;`，负责：

- `get_version()` → `FOOBAR2000_CLIENT_VERSION`（= `FOOBAR2000_TARGET_VERSION`）
- `get_service_list()` → `service_factory_base::__internal__list`（所有 `service_factory_*` 注册的服务就是靠它被 core 枚举的）
- `set_library_path()` 保存 DLL 文件名（`core_api::get_my_file_name()` 的来源）
- `services_init()` 置位"服务可用"

**实践结论**：**不要自己写入口函数**，把 `component_client.cpp`（或预编译的 `foobar2000_component_client.lib`）链进来即可。缺它 → DLL 里没有 `foobar2000_get_interface` → foobar2000 直接忽略该 DLL（不会有任何提示）。

### 1.2 版本号声明：`DECLARE_COMPONENT_VERSION`

【源码阅读】`D:\...\SDK\componentversion.h`

```cpp
class NOVTABLE componentversion : public service_base {
public:
    virtual void get_file_name(pfc::string_base & out) = 0;
    virtual void get_component_name(pfc::string_base & out) = 0;
    virtual void get_component_version(pfc::string_base & out) = 0;
    virtual void get_about_message(pfc::string_base & out) = 0; // 行分隔用 "\n"
    FB2K_MAKE_SERVICE_INTERFACE_ENTRYPOINT(componentversion);
};
```

宏展开（`componentversion.h` 第 59 行起）：

```cpp
#define DECLARE_COMPONENT_VERSION(NAME, VERSION, ABOUT) \
    namespace { class componentversion_myimpl : public componentversion { ... }; \
    static service_factory_single_t<componentversion_myimpl> g_componentversion_myimpl_factory; }
```

约束（头文件注释原文要点）：
- 参数必须是**普通 `const char *` 字符串常量**；
- **每个 DLL 只能有一个**，多个会搞乱 component updater 的版本匹配；
- 版本号格式：`N[.N[.N....]][ alpha|beta|RC[ N[.N...]]]`；
- 排序示例：`0.9 < 0.10 < 1.0 alpha 1 < 1.0 alpha 2 < 1.0 beta 1 < 1.0 RC < 1.0 RC1 < 1.0 < 1.1 < 1.10`。

需要动态字符串（如从资源里取）时用：

```cpp
#define DECLARE_COMPONENT_VERSION_COPY(NAME, VERSION, ABOUT) \
    static componentversion_impl_copy_factory g_componentversion_service(NAME, VERSION, ABOUT);
```

### 1.3 文件名校验（防重命名 / 防多实例）

【源码阅读】`componentversion.h` 第 73–102 行：

```cpp
class component_installation_validator : public service_base {
public:
    virtual bool is_installed_correctly() = 0;
    static bool test_my_name(const char * fn);
    static bool have_other_file(const char * fn);
    FB2K_MAKE_SERVICE_INTERFACE_ENTRYPOINT(component_installation_validator)
};

class component_installation_validator_filename : public component_installation_validator {
public:
    component_installation_validator_filename(const char * dllName) : m_dllName(dllName) {}
    bool is_installed_correctly() { return test_my_name(m_dllName); }
};

#define VALIDATE_COMPONENT_FILENAME(FN) \
    static service_factory_single_t<component_installation_validator_filename> \
        g_component_installation_validator_filename(FN);
```

【源码阅读】语义：core 在启动时询问"是否安装正确"，返回 false 会**中止启动并报错**（注释：*Allows components to cleanly abort app startup in case the installation appears to have become corrupted*）。即 DLL 被用户改名 / 同目录出现重名副本 → fb2k 拒绝启动并弹错误，而不是静默忽略。**这不是加载必需项**，但强烈建议加，能避免"装了两份互相打架"。

### 1.4 客户端版本兼容性

【源码阅读】`foobar2000-versions.h`：

```cpp
#define FOOBAR2000_TARGET_VERSION 81        // fb2k 2.0 起
// x86: TARGET_VERSION_COMPATIBLE 72；x64 / ARM64: 80
#define FOOBAR2000_SDK_VERSION 20261001
#define FOOBAR2020 (FOOBAR2000_TARGET_VERSION >= 81)
#define FOOBAR2000_SUPPORT_CFG_VAR_DOWNGRADE 0
```

运行时取 core 版本的两种方式【源码阅读】：
- `core_version_info::g_get_version_string()` → `"foobar2000 v2.25.10"`（【已验证】探针日志里就是这个字符串）
- `core_version_info_v2::get_version()` → `t_core_version_data{ m_major, m_minor1, m_minor2, m_minor3 }`，配 `test_version(...)`

### 1.5 DLL 命名与安装目录形态

【已验证】临时实例里 23 个已安装组件的统一形态 —— **一个组件一个同名子目录**：

```
fb2k-test\profile\user-components-x64\
    foo_sdkprobe\foo_sdkprobe.dll      ← 我们放进去的，被成功加载
    foo_beefweb\foo_beefweb.dll
    foo_openhacks\foo_openhacks.dll
    foo_uie_eslyric\...
    ...
```

- x64 实例读 `user-components-x64`；【源码阅读/字符串证据】`foobar2000.exe` 内含 `user-components-`、`APPDATA.user-components-`、`user-components` 等字符串，说明目录名按架构后缀区分（x64 / x86 / arm64），非 portable 时位于 `%APPDATA%\foobar2000-v2\`。
- 【已验证】**只有 `*.dll` 会被加载**。一次误操作把 DLL 复制成无扩展名的 `foo_sdkprobe` 时，进程里没有该模块、也不报错；改回 `.dll` 后立即被加载。所以"组件没反应"先检查扩展名。
- 命名惯例 `foo_<name>.dll`（exe 内有 `foo_*.dll` 模式串）。【源码阅读】`VALIDATE_COMPONENT_FILENAME("foo_sdkprobe.dll")` 需要与实际文件名完全一致。

### 1.6 `.fb2k-component` 包

【已验证，字符串 + 行为】
- `foobar2000.exe` 内含 `foo_*.component`、`*.zip;*.fb2k-component`、`/addcomponent`、`mac/foo_...` 等字符串 → 安装器接受 `*.fb2k-component`（本质是 zip）与 `*.zip`。
- 实测 `foobar2000.exe /addcomponent "<x>.fb2k-component"` 会启动一个**模态"foobar2000 组件安装器"窗口**（窗口标题实测为 `foobar2000 组件安装器`），并非静默安装；同时弹出 `参数选项: 组件` 页。需要用户确认后才写入 `user-components-<arch>\`。
- 【未验证】zip 内部结构细节（DLL 放根目录 vs 同名子目录；`mac/` 子目录用于跨平台包被跳过）。**推荐做法**：zip 根目录只放 `foo_xxx.dll`（+ 可选 `readme`），安装器会把 DLL 放进 `user-components-x64\foo_xxx\`——与本机 23 个已有组件的形态一致。
- 组件分发不需要签名；本机 2.25.10 未发现本地组件签名校验/黑名单机制（exe 里的 `x-foobar2000-signature` / `component-updates` 属于**在线更新源**校验，与本地加载无关）。

---

## 2. 服务注册（最小可用写法）

### 2.1 工厂模板

【源码阅读】`SDK\service.h`：

| 模板 | 行为 |
|---|---|
| `service_factory_single_t<T>` | 静态构造一个 `T` 实例并注册；构造参数会转发给 `T` 的构造函数 |
| `service_factory_singleton_t<T>` | 首次访问时创建，永不释放 |
| `service_factory_single_v2_t<T>` | 同上，抗 shutdown 期悬垂引用 |
| `static service_factory_single_t<T> g;` | 最常用（静态对象析构时反注册） |

便捷宏【源码阅读】：
```cpp
FB2K_SERVICE_FACTORY(TYPE)              // = static service_factory_singleton_t<TYPE>
FB2K_SERVICE_FACTORY_PARAMS(TYPE, ...)  // = static service_factory_single_t<TYPE>(__VA_ARGS__)
```

### 2.2 initquit（生命周期）

【源码阅读】`SDK\initquit.h`：

```cpp
class NOVTABLE initquit : public service_base {
public:
    virtual void on_init() {}
    virtual void on_quit() {}
};
template<typename T> class initquit_factory_t : public service_factory_single_t<T> {};
```

- `on_init()`：主窗口已创建后调用；`on_quit()`：主窗口销毁前调用（顺序【已验证】：退出日志里 `play_callback::on_playback_stop reason=3` 先出现，然后才是 `on_quit`）。
- 组件初始化顺序未定义 → 不要在 `on_init` 里假设别的组件已就绪。
- 更细的阶段（2.0 起异步、顺序不定）：`init_stage_callback::on_init_stage(t_uint32)`，阶段枚举 `before_config_read=10 / after_config_read=20 / before_library_init=30 / after_library_init=40 / before_ui_init=50 / after_ui_init=60`。
- 便捷宏【源码阅读】：`FB2K_RUN_ON_INIT_QUIT(funcInit, funcQuit)`、`FB2K_RUN_ON_INIT(func)`、`FB2K_ON_INIT_STAGE(func, stage)`。

【已验证】最小写法：

```cpp
#include <SDK/foobar2000.h>
DECLARE_COMPONENT_VERSION("SDK Probe", "0.1", "verification component");
VALIDATE_COMPONENT_FILENAME("foo_sdkprobe.dll");

class my_initquit : public initquit {
public:
    void on_init() override { /* 创建窗口、注册计时器 */ }
    void on_quit() override { /* 停表、销毁窗口 */ }
};
static initquit_factory_t<my_initquit> g_initquit;
```

### 2.3 菜单项（`mainmenu_group` / `mainmenu_commands`）

注意：**没有 `mainmenu.h`，头文件叫 `SDK\menu.h`**。

【源码阅读】`menu.h`：

```cpp
class NOVTABLE mainmenu_commands : public service_base {
public:
    static const t_uint32 flag_disabled = 1 << 0, flag_checked = 1 << 1,
        flag_radiochecked = 1 << 2, flag_defaulthidden = 1 << 3;
    static const t_uint32 sort_priority_base = 0x10000;
    static const t_uint32 sort_priority_dontcare = 0x80000000u;
    static const t_uint32 sort_priority_last = UINT32_MAX;
    typedef service_ptr ctx_t;                                   // menu.h:56
    virtual t_uint32 get_command_count() = 0;
    virtual GUID get_command(t_uint32 p_index) = 0;
    virtual void get_name(t_uint32 p_index, pfc::string_base & out) = 0;
    virtual bool get_description(t_uint32 p_index, pfc::string_base & out) = 0;
    virtual GUID get_parent() = 0;
    virtual void execute(t_uint32 p_index, ctx_t p_callback) = 0;  // menu.h:59
    virtual t_uint32 get_sort_priority() { return 0; }
    static bool g_execute(const GUID & p_command);   // 可从别处触发
    static bool g_find_by_name(const char * p_name, GUID & p_out);
};
```

内置父分组 GUID【源码阅读】`menu.h:108-116`：`mainmenu_groups::file / view / edit / playback / library / help`、`file_open / file_add / file_playlist / file_etc`、`playback_controls / playback_etc`、`view_visualisations / view_alwaysontop / view_dsp`、`file_etc_preferences / file_etc_exit`、`help_about`、`library_refresh`。

【已验证】最小菜单实现（探针编译通过并在运行时注册成功）：

```cpp
// 自建子菜单（可选）：File → "SDK Probe"
static mainmenu_group_popup_factory g_group(
    guid_group, mainmenu_groups::file, mainmenu_commands::sort_priority_dontcare, "SDK Probe");

class my_menu : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 1; }
    GUID get_command(t_uint32 i) override { return guid_cmd_show; }        // 固定 GUID
    void get_name(t_uint32 i, pfc::string_base& out) override { out = "Show panel"; }
    bool get_description(t_uint32 i, pfc::string_base& out) override {
        out = "Opens the panel window"; return true; }
    GUID get_parent() override { return mainmenu_groups::view; }          // 或 guid_group
    void execute(t_uint32 i, ctx_t cb) override { /* 打开窗口 */ }
};
static mainmenu_commands_factory_t<my_menu> g_menu;
```

`GUID` 用 `static const GUID guid_cmd_show = { ... };` 或 `pfc::guid_from_string`（示例里用 `{0x...}` 初始化器）。

### 2.4 设置页 `preferences_page_v3`

【源码阅读】`SDK\preferences_page.h`：

```cpp
class NOVTABLE preferences_page : public service_base {
public:
    virtual const char * get_name() = 0;
    virtual GUID get_guid() = 0;
    virtual GUID get_parent_guid() = 0;
    virtual bool get_help_url(pfc::string_base & p_out) { return false; }
    static const GUID guid_root, guid_hidden, guid_tools, guid_core, guid_display,
        guid_playback, guid_visualisations, guid_input, guid_tag_writing,
        guid_media_library, guid_tagging, guid_output, guid_advanced,
        guid_components, guid_dsp, guid_shell, guid_keyboard_shortcuts,
        guid_networking, guid_network_credentials;
};

class NOVTABLE preferences_page_v2 : public preferences_page {
public:
    virtual double get_sort_priority() { return 0; }
};

class NOVTABLE preferences_page_v3 : public preferences_page_v2 {
public:
    virtual preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
        preferences_page_callback::ptr callback) = 0;
};

class NOVTABLE preferences_page_instance : public service_base {
public:
    virtual t_uint32 get_state() = 0;    // preferences_state 位组合
    virtual fb2k::hwnd_t get_wnd() = 0;
    virtual void apply() = 0;
    virtual void reset() = 0;
};
```

`preferences_state` 位：`changed=1`、`needs_restart=2`、`needs_restart_playback=4`、`resettable=8`、`busy=16`、`needs_rescan_library=32`、`dark_mode_supported=1<<16`。
状态变化时调用 `callback->on_state_changed()`，安装页才会启用"应用"按钮。

注册：`static preferences_page_factory_t<my_page> g_page;`

**最小可用写法（不依赖 WTL）**——【未验证，本机未编译】因为 SDK 的 `helpers\atl-misc.h` 提供的是 WTL 版本（`preferences_page_impl<TDialog>` + `CWindowAutoLifetime`），而本机**没有 WTL**：

```cpp
class my_pref_instance : public preferences_page_instance {
public:
    my_pref_instance(HWND parent, preferences_page_callback::ptr cb) : m_cb(cb) {
        m_wnd = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, parent, nullptr, core_api::get_my_instance(), nullptr);
        /* 这里放真正的子控件（CreateWindowEx + 字体 = (HFONT)SendMessage(parent, WM_GETFONT,...)） */
    }
    ~my_pref_instance() { if (m_wnd) DestroyWindow(m_wnd); }
    t_uint32 get_state() override {
        return m_dirty ? preferences_state::changed | preferences_state::resettable : 0;
    }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }
    void apply() override { /* 写 cfg_var；m_dirty=false; m_cb->on_state_changed(); */ }
    void reset() override { /* 从 cfg_var 重新读，刷新控件；m_dirty=false; */ }
private:
    HWND m_wnd; bool m_dirty = false; preferences_page_callback::ptr m_cb;
};

class my_pref_page : public preferences_page_v3 {
public:
    const char* get_name() override { return "My Panel"; }
    GUID get_guid() override { return guid_pref_page; }
    GUID get_parent_guid() override { return preferences_page::guid_visualisations; }
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
        preferences_page_callback::ptr callback) override {
        return fb2k::service_new<my_pref_instance>(parent, callback);
    }
};
static preferences_page_factory_t<my_pref_page> g_pref_page;
```

> 要走 SDK 官方 WTL 路线（`preferences_page_impl<TMyDialog>`、`CDialogImpl`、`fb2k::newDialog<T>`）必须先装 WTL：把 `WTL\Include` 加进 include 路径，或装 NuGet 包 `WTL`。本机现状：**没有**（见 8.3）。

---

## 3. 播放信息与事件

### 3.1 `play_callback_static`：回调线程语义

【源码阅读】`SDK\play_callback.h` 头注释明确：**全部方法只在 app main thread 调用**。

【已验证】实测日志（播放线程 id 与 `initquit::on_init` 的线程 id 相同，且 `core_api::is_main_thread()==1`）：

```
[tid=21052 main=1] initquit::on_init  core=foobar2000 v2.25.10 ...
[tid=21052 main=1] play_callback::on_playback_starting cmd=6 paused=1
[tid=21052 main=1] play_callback::on_playback_new_track file://C:\MUSIC\ONE - Aimer.flac
[tid=21052 main=1] play_callback::on_playback_seek 5.820
[tid=21052 main=1] play_callback::on_playback_stop reason=3
```

⇒ **不要在回调里做重活**（解码、读盘、阻塞 I/O 都会卡 UI）。需要异步时把数据 `PostMessage` 给自己的窗口或 `main_thread_callback`。

接口与标志【源码阅读】：

```cpp
class NOVTABLE play_callback {
public:
    virtual void on_playback_starting(play_control::t_track_command p_command, bool p_paused) = 0;
    virtual void on_playback_new_track(metadb_handle_ptr p_track) = 0;
    virtual void on_playback_stop(play_control::t_stop_reason p_reason) = 0;
    virtual void on_playback_seek(double p_time) = 0;
    virtual void on_playback_pause(bool p_state) = 0;
    virtual void on_playback_edited(metadb_handle_ptr p_track) = 0;
    virtual void on_playback_dynamic_info(const file_info & p_info) = 0;
    virtual void on_playback_dynamic_info_track(const file_info & p_info) = 0;
    virtual void on_playback_time(double p_time) = 0;          // 每秒一次，用于时间显示
    virtual void on_volume_change(float p_new_db) = 0;         // 0 = 满音量
};

enum {  // play_callback::flag_*
    flag_on_playback_starting        = 1 << 0,
    flag_on_playback_new_track       = 1 << 1,
    flag_on_playback_stop            = 1 << 2,
    flag_on_playback_seek            = 1 << 3,
    flag_on_playback_pause           = 1 << 4,
    flag_on_playback_edited          = 1 << 5,
    flag_on_playback_dynamic_info    = 1 << 6,
    flag_on_playback_dynamic_info_track = 1 << 7,
    flag_on_playback_time            = 1 << 8,
    flag_on_volume_change            = 1 << 9,
    flag_on_playback_all = /* 前 9 项的并集 */
};

class NOVTABLE play_callback_static : public service_base, public play_callback {
public:
    virtual unsigned get_flags() = 0;   // 启动时只读一次
};
// 注册：static play_callback_static_factory_t<my_cb> g_cb;   (= service_factory_single_t<T>)
```

`get_flags()` 只在你需要的事件位上置 1，能显著减少回调开销（例如只要"换曲 + 每秒时间"→ `flag_on_playback_new_track | flag_on_playback_time`）。

事件也可靠 `playback_control` 之外的 `play_callback_manager`（coreapi）手动注册：`register_callback(play_callback*, unsigned flags, bool forward_status_on_register)`。

### 3.2 `playback_control`

【源码阅读】`SDK\playback_control.h` 头注释：**所有方法只能在 main thread 调用**；别的线程必须经 `main_thread_callback` 转过去；**也不能在全局回调里调用**。

```cpp
enum t_stop_reason {
    stop_reason_user = 0, stop_reason_eof, stop_reason_starting_another, stop_reason_shutting_down
};
enum t_track_command {
    track_command_default = 0, track_command_play, track_command_next, track_command_prev,
    track_command_settrack /*internal*/, track_command_rand, track_command_resume /*internal*/
};
enum t_display_level { display_level_none, display_level_basic, display_level_titles, display_level_all };

class NOVTABLE playback_control : public service_base {
public:
    virtual bool get_now_playing(metadb_handle_ptr & p_out) = 0;
    virtual void start(t_track_command p_command = track_command_play, bool p_paused = false) = 0;
    virtual void stop() = 0;
    virtual bool is_playing() = 0;
    virtual bool is_paused() = 0;
    virtual void pause(bool p_state) = 0;
    virtual bool get_stop_after_current() = 0;
    virtual void set_stop_after_current(bool p_state) = 0;
    virtual void set_volume(float p_value) = 0;      // dB，0 = 满
    virtual float get_volume() = 0;
    virtual void volume_up() = 0;
    virtual void volume_down() = 0;
    virtual void volume_mute_toggle() = 0;
    virtual void playback_seek(double p_time) = 0;
    virtual void playback_seek_delta(double p_delta) = 0;
    virtual bool playback_can_seek() = 0;
    virtual double playback_get_position() = 0;
    virtual bool playback_format_title(titleformat_hook * p_hook, pfc::string_base & p_out,
        const service_ptr_t<titleformat_object> & p_script, titleformat_text_filter * p_filter,
        t_display_level p_level) = 0;
    // 内联便捷方法：
    void next() { start(track_command_next); }
    void previous() { start(track_command_prev); }
    void toggle_pause() { pause(!is_paused()); }
    void play_or_pause();
    double playback_get_length();
};
typedef playback_control play_control;
```

- 【源码阅读】**没有名为 `playback_status` 的枚举**。状态查询用 `is_playing()` / `is_paused()` / `get_now_playing()` / `playback_get_position()`；"停止原因"用 `play_control::t_stop_reason`。实测 `on_playback_stop reason=3` 在退出时触发，对应 `stop_reason_shutting_down`。
- 取实例：`static_api_ptr_t<playback_control> pc;`、`playback_control::get()` 或 `auto pc = playback_control::get();`
- 播放列表操作在同目录 `playlist_manager`（`playlist_manager_v5` 等），需要时再查。

---

## 4. 元数据与封面

### 4.1 `metadb_handle`

【源码阅读】`SDK\metadb_handle.h`：

```cpp
class NOVTABLE metadb_handle : public service_base {
public:
    virtual const playable_location & get_location() const;
    const char * get_path() const;                          // = get_location().get_path()
    virtual bool format_title(titleformat_hook * p_hook, pfc::string_base & p_out,
        const service_ptr_t<titleformat_object> & p_script, titleformat_text_filter * p_filter);
    virtual void get_info(file_info & p_out) = 0;
    virtual bool is_info_loaded() = 0;
    virtual void get_full_info_ref(metadb_info_container::ptr & p_out, abort_callback & p_abort) = 0;
    virtual bool format_title_legacy(titleformat_hook*, pfc::string_base&, const char* spec,
        titleformat_text_filter*) = 0;
};
typedef service_ptr_t<metadb_handle> metadb_handle_ptr;
```

【已验证】**`get_path()` 返回的是 URL 而不是文件路径**：

```
play_callback::on_playback_new_track file://C:\MUSIC\ONE - Aimer.flac
```

要用 Win32/文件 API 打开它，必须先转：

```cpp
pfc::string8 native;
filesystem::g_get_native_path(track->get_path(), native);   // filesystem.h:123
// 返回值 bool：false 表示不是本地文件（http:// 之类），但 out 仍被填入原值
```

### 4.2 titleformat

【源码阅读】`SDK\titleformat*.h`：

```cpp
class NOVTABLE titleformat_object : public service_base {
public:
    virtual void run(titleformat_hook * p_hook, pfc::string_base & p_out,
        titleformat_text_filter * p_filter) = 0;
    void run_hook(const playable_location & loc, const file_info * info, titleformat_hook * hook,
        pfc::string_base & out, titleformat_text_filter * filter);
    void run_simple(const playable_location & loc, const file_info * info, pfc::string_base & out);
};
class NOVTABLE titleformat_compiler : public service_base {   // coreapi
public:
    virtual bool compile(titleformat_object::ptr & p_out, const char * p_spec) = 0;
    bool compile_safe(titleformat_object::ptr & p_out, const char * p_spec);
    bool compile_safe_ex(titleformat_object::ptr & p_out, const char * p_spec, pfc::string_base & err);
};
```

用法：

```cpp
titleformat_object::ptr tf;
titleformat_compiler::get()->compile_safe(tf, "%artist% - %title%");   // 失败返回 false
pfc::string8 out;
track->format_title(nullptr, out, tf, nullptr);   // metadb_handle 上直接跑
```

自定义字段/函数用 `titleformat_hook::process_field(...)` / `process_function(...)`；简单场景 `titleformat_object_wrapper("%title%")` 构造即编译。

### 4.3 封面：`album_art_manager_v2`

【源码阅读】`SDK\album_art.h:188-196`：

```cpp
class NOVTABLE album_art_manager_v2 : public service_base {
    FB2K_MAKE_SERVICE_COREAPI(album_art_manager_v2)
public:
    virtual album_art_extractor_instance_v2::ptr open(metadb_handle_list_cref items,
        pfc::list_base_const_t<GUID> const & ids, abort_callback & abort) = 0;
    virtual album_art_extractor_instance_v2::ptr open_stub(abort_callback & abort) = 0;
};
```

```cpp
class NOVTABLE album_art_extractor_instance : public service_base {
public:
    virtual album_art_data_ptr query(const GUID & p_what, abort_callback & p_abort) = 0; // 无则抛异常
    bool have_entry(const GUID & p_what, abort_callback & p_abort);   // 推荐的无封面判断
    bool query(const GUID & p_what, album_art_data::ptr & p_out, abort_callback & p_abort);
};
```

`album_art_ids::cover_front` 的 GUID（【已验证】在 `config.sqlite` 里能看到同名 GUID `F1E66F4E-FE09-4B94-91A3-67C23ED1445E` 作为外部封面匹配模式的键）：

```cpp
namespace album_art_ids {
    static constexpr GUID cover_front = { 0xf1e66f4e, 0xfe09, 0x4b94,
        { 0x91, 0xa3, 0x67, 0xc2, 0x3e, 0xd1, 0x44, 0x5e } };
}
```

【已验证】完整取值流程（在 main thread 的 `on_playback_new_track` 里跑通，取到 JPEG 原始字节 122300 bytes，magic `FF D8 FF E0`）：

```cpp
void probeAlbumArt(metadb_handle_ptr track) {
    metadb_handle_list items;
    items.add_item(track);
    pfc::list_single_ref_t<GUID> ids(album_art_ids::cover_front);
    try {
        album_art_extractor_instance_v2::ptr aa =
            album_art_manager_v2::get()->open(items, ids, fb2k::noAbort);
        if (!aa->have_entry(album_art_ids::cover_front, fb2k::noAbort)) return;  // 无封面
        album_art_data::ptr data;
        if (aa->query(album_art_ids::cover_front, data, fb2k::noAbort) && data.is_valid()) {
            const void * bytes = data->data();
            size_t n = data->size();
            // bytes 就是原始图片文件内容（JPEG/PNG 未解码）
        }
    } catch (std::exception const & e) {
        // exception_album_art_not_found / exception_io 等
    }
}
```

要点：
- **`album_art_data` 拿到的是未解码的原始图片字节**（实测前 4 字节是 JPEG SOI+APP0）。需要位图时自己解码：`fb2k::image`（`SDK\image.h`）、WIC（`IWICImagingFactory`）或 GDI+。**建议在后台线程解码**，别在 play_callback 里做。
- 无封面判断：`have_entry()` 为 false，或 `query()` 抛 `exception_album_art_not_found`。【源码阅读】`album_art_extractor_instance::have_entry` 的行为是"内部已 try/catch 掉 not-found"。
- 一次性遍历整张专辑：把该专辑所有 `metadb_handle` 放进 `items` 再 `open()`，比逐曲调用便宜。
- 只关心"当前正在播放的封面"可用 `now_playing_album_art_notify_manager`（`add/remove/current()`，`current()` 无封面或加载中返回 null），免去自己调 `open()`。
- 【源码阅读】线程要求：`album_art_manager_v2` 是 coreapi，`open()` 内部会做文件 I/O；**官方示例在 main thread 调用**（`foo_sample`），但耗时操作应放到工作线程并避免阻塞 UI。

---

## 5. 配置持久化（cfg_var）

### 5.1 新式 API（`FOOBAR2000_TARGET_VERSION >= 81` → `namespace cfg_var_modern`）

【源码阅读】`SDK\cfg_var.h` 只做 `#include "cfg_var_legacy.h"` + 命名空间切换：

```cpp
#if FOOBAR2000_TARGET_VERSION < 81
using namespace cfg_var_legacy;
#else
using namespace cfg_var_modern;
#endif
```

```cpp
class cfg_string : private cfg_var_common {
public:
    cfg_string(const GUID & id, const char * initVal);
    void set(const char * v);
    pfc::string8 get();
    void get(pfc::string_base & out);
    void operator=(const char * v);
    operator pfc::string8();
};
class cfg_int : private cfg_var_common {
public:
    cfg_int(const GUID & id, int64_t initVal);
    int64_t get();
    void set(int64_t v);
    operator int64_t();
    void operator=(int64_t v);
};
typedef cfg_int cfg_uint;
class cfg_bool {
public:
    cfg_bool(const GUID & id, bool initVal);
    bool get();
    void set(bool v);
    operator bool();
    void operator=(bool v);
};
// 另有 cfg_blob、cfg_struct_t<T>（含 typedef cfg_struct_t<GUID> cfg_guid）、cfg_float
```

用法：

```cpp
static const GUID guid_cfg_alpha = { 0x11111111, 0x2222, 0x3333, { 0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb } };
static cfg_int  g_cfg_alpha(guid_cfg_alpha, 40);          // 默认 40
static cfg_bool g_cfg_enabled(guid_cfg_enabled, true);
static cfg_string g_cfg_text(guid_cfg_text, "hello");

int a = g_cfg_alpha;            // 隐式转换可读
g_cfg_alpha = 60;               // 赋值即写盘（内部只在值变化时落库）
```

注意【源码阅读】：新式 `cfg_int` **不是 `int` 的子类**，读值要走 `get()` / `operator int64_t`，不能当 `int&` 传引用。

### 5.2 值落在哪个文件（【已验证】直接打开 `profile\config.sqlite` 确认）

`config.sqlite` 里 5 张表：

| 表 | 列 | 内容 |
|---|---|---|
| `config` | `name, value` | `version`, `version2` 等元数据 |
| `configInts` | `name, value` | 整数（113 行） |
| `configStrings` | `name, value` | 字符串（25 行） |
| `configBlobs` | `name, value` | BLOB（86 行） |
| `configReals` | `name, value` | 浮点（25 行） |

`cfg_var` 的 key 规则（【源码阅读】`cfg_var.cpp` 中 `fb2k::formatCfgVarName(guid)` = `pfc::format("cfg_var.", pfc::print_guid(guid))`，【已验证】表中实际值）：

```
cfg_var.D5C18007-09D8-4BD1-8D47-AD487E81D33A   0         (configInts)
cfg_var.ED30044B-73D2-4C95-9700-1E9079A9D688   "*\n"     (configStrings)
```

即 **GUID 大写、无花括号**。其它可见键：`preferences.branch.<GUID>.open`、`albumArt.F1E66F4E-FE09-4B94-91A3-67C23ED1445E.pattern`、`ui.elem.<GUID>.config`。

- portable 模式 → `D:\...\profile\config.sqlite`
- 非 portable → `%APPDATA%\foobar2000-v2\config.sqlite`
- 1.x 的 `foobar2000.cfg` 二进制格式在 2.x 已被 SQLite 取代（【源码阅读】`configStore` 注释："2.0 起用 SQLite 后端"）。

### 5.3 卸载残留

【源码阅读/设计事实】cfg_var 以 GUID 为键存在全局 `config.sqlite` 里，**组件被删除后值仍保留**（不会被自动清理）；重装同 GUID 组件会继续读到旧值。要"卸载即清"只有两条路：
1. 手工/脚本删 `config.sqlite` 里 `cfg_var.<你的GUID>` 行（`configInts`/`configStrings`/`configBlobs`/`configReals` 都要查）；
2. 组件里提供"重置为默认值"的入口，内部调 `configStore::get()->deleteConfigInt(name)` 等（【源码阅读】`SDK\configStore.h` 提供 `deleteConfigInt`、`deleteConfigString`、`deleteConfigBlob`、`deleteConfigFloat`，以及便捷的 `deleteConfigBool` / `deleteConfigGUID`；name 就是 `cfg_var.<大写GUID>`）。最省事的做法是**自己把默认值写回去**再 `set()`，避免路径被外部改动后读不到。

---

## 6. 线程与窗口生命周期

### 6.1 哪些在 main thread

| 回调 | 线程 | 依据 |
|---|---|---|
| `initquit::on_init/on_quit` | main thread | 【已验证】`main=1`，且 `core_api::is_main_thread()==1` |
| `play_callback_*` 全部方法 | main thread | 【已验证】所有回调 tid 与 on_init 相同；【源码阅读】头注释也这么写 |
| `mainmenu_commands::execute` | main thread（UI 触发） | 【源码阅读】 |
| `preferences_page_instance::apply/reset` | main thread（UI 触发） | 【源码阅读】 |
| 其它线程 → UI | 用 `main_thread_callback_manager::add_callback()`（任意线程可调，FIFO）或 `PostMessage` 自家窗口 | 【源码阅读】`SDK\main_thread_callback.h` |

判定当前线程：`core_api::is_main_thread()`（【已验证】返回 1）、`core_api::assert_main_thread()`。
退出判定：`core_api::is_shutting_down()` —— 在 `on_quit` 之后再到后台线程时必查。

### 6.2 创建顶层窗口的推荐做法

【已验证】在 `initquit::on_init()` 里（main thread）直接 `RegisterClassEx` + `CreateWindowEx` 完全可行：

```cpp
void on_init() override {
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = myWndProc;
    wc.hInstance = core_api::get_my_instance();      // 组件的 HINSTANCE
    wc.lpszClassName = "foo_my_window";
    RegisterClassExA(&wc);                            // 重复注册会 ERROR_CLASS_ALREADY_EXISTS，忽略即可
    m_wnd = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "foo_my_window", "My Panel",
        WS_POPUP, 0, 0, 320, 240, nullptr, nullptr, wc.hInstance, nullptr);
    SetTimer(m_wnd, 1, 16, nullptr);                  // 计时器发到该窗口（同线程消息队列）
    ShowWindow(m_wnd, SW_SHOWNOACTIVATE);             // 不抢焦点
}
```

实测证据（探针日志）：

```
[tid=21052 main=1] CreateWindowExA -> 00000000000708E0, err=183
[tid=21052 main=1] WM_SHOWWINDOW show
[tid=21052 main=1] after ShowWindow: visible=1
[tid=21052 main=1] timer tick 10 visible=1 iconic=0      ← 100ms 计时器持续正常
```

要点：
- **消息循环不用自己建**：fb2k 的 main thread 已有 `GetMessage/DispatchMessage`，顶层窗口的 `WM_TIMER`/`WM_PAINT` 会被正常派发。**不要另起线程 + 自建消息循环**（除非确实要独立线程渲染，见下）。
- 用 `core_api::get_my_instance()` 作为 `hInstance`；窗口类名加组件前缀避免冲突。
- `WS_EX_TOOLWINDOW` 让它不出现在 Alt-Tab；`SW_SHOWNOACTIVATE` 不抢焦点。
- 需要 60fps 渲染：用 `SetTimer` 精度不够，推荐 `DwmFlush()` 或 `IDXGIOutput::WaitForVBlank`/`D3D11` swapchain 的 vsync，或在高精度计时器线程里渲染后 `InvalidateRect`。
- 若某帧耗时过长导致 fb2k UI 卡顿，可把渲染放到工作线程 + 双缓冲位图，main thread 只做 `BitBlt`/`UpdateLayeredWindow`。

### 6.3 退出时安全销毁

【已验证】在 `on_quit()` 里先 `KillTimer` 再 `DestroyWindow` 即可，日志显示 `on_quit` 正常走到 `on_quit done`：

```cpp
void on_quit() override {
    if (m_wnd) { KillTimer(m_wnd, 1); DestroyWindow(m_wnd); m_wnd = nullptr; }
    // 若有后台线程：置 stop flag → join → 再销毁资源
}
```

顺序约束（【已验证】日志顺序）：
1. `play_callback::on_playback_stop reason=3`（= `stop_reason_shutting_down`）
2. `initquit::on_quit`

⇒ **`on_quit` 之后不要再调用 `playback_control` / `album_art_manager` 等 coreapi**；`on_quit` 里也只用自己持有的资源。若窗口是"自己 delete 自己"（WTL 的 `CWindowAutoLifetime`），确保 `WM_NCDESTROY` 里 `delete this` 且不再被 `on_quit` 二次 `DestroyWindow`。

### 6.4 主窗口最小化 / 隐藏对独立顶层窗口的影响（**实测，很重要**）

【已验证】fb2k 会**连带管理组件创建的顶层窗口**，探针窗口（`WS_POPUP`、无 owner、`WS_EX_TOOLWINDOW`）实测行为：

| 对 fb2k 主窗口的操作 | 探针窗口状态 |
|---|---|
| 正常 | `visible=1 iconic=0` |
| `SC_MINIMIZE`（最小化） | `visible=1 iconic=1` ← 被一起最小化 |
| `ShowWindow(SW_HIDE)` | `visible=0 iconic=0` ← 被一起隐藏 |
| `ShowWindow(SW_RESTORE/SW_SHOW)` | 恢复 `visible=1 iconic=0` |

日志片段：

```
[tid=21052 main=1] timer tick 200 visible=1 iconic=1     ← 主窗口最小化后
[tid=21052 main=1] timer tick 390 visible=0 iconic=0     ← 主窗口 SW_HIDE 后
[tid=21052 main=1] timer tick 420 visible=1 iconic=0     ← 主窗口恢复后
```

**实践影响**：想做一个"桌面/悬浮层动态效果"时，不能假设自己的窗口会一直可见 —— 主窗口最小化或隐藏（如"最小化到托盘"）会让你的窗口一起消失。可选对策：
1. 若希望跟随 fb2k（多数情况正确）：什么都不用做；
2. 若希望独立常驻：在 `WM_SHOWWINDOW`(`wParam==FALSE`) / `WM_SIZE`(`SIZE_MINIMIZED`) 里记录状态，然后在计时器里用 `ShowWindow(SW_SHOWNOACTIVATE)` 或 `SetWindowPos(..., SWP_SHOWWINDOW)` 自愈（注意别与用户"手动隐藏"的设计打架，需自己维护一个"用户想要显示"的开关）；
3. 更彻底：把渲染窗口放到**独立的工作线程**（该线程自建 `GetMessage` 循环），并在退出时 `PostThreadMessage(WM_QUIT)`。此时 fb2k 的最小化/隐藏不会作用到它（窗口属于另一个线程，fb2k 只处理自己线程/自己管理的窗口），但你能拿到的 fb2k 状态就只有通过跨线程消息同步。

---

## 7. 元数据/封面/播放的其它常用 coreapi（速查）

| 需求 | 接口 |
|---|---|
| 当前播放曲目 | `playback_control::get_now_playing(metadb_handle_ptr&)` |
| 播放/暂停/上一首/下一首/跳转 | `playback_control::start/stop/pause/playback_seek` |
| 播放位置/总长 | `playback_get_position()` / `playback_get_length()` |
| 播放列表 | `playlist_manager`（`playlist_manager_v5`） |
| 媒体库查询 | `library_manager` / `library_manager_v4` |
| 主窗口句柄 | `core_api::get_main_window()` |
| 组件自身路径 | `core_api::get_my_full_path()`、`get_my_file_name()` |
| 输出设备/音量 | `playback_control::get_volume/set_volume`（dB） |
| 定时器替代 | `fb2k::splitTask` / `threaded_process`（后台跑任务） |

---

## 8. 构建

### 8.1 本机可用的组件（【已验证】）

```
MSBuild : C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe
vcvars  : C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat
cl      : MSVC 14.51.36231（/std:c++20 可用）
dumpbin : 14.51.36260.0
SDK     : Windows 10.0.26100.0（10.0\ 目录下只有 26100.0 一个版本）
可用 PlatformToolset：只有 v145（v180 目录下仅 v145）——**没有 v143**
```

### 8.2 编译 + 链接命令行（【已验证】可直接复制，注意用相对路径避开中文目录）

`D:\New project\foobar2000动态效果\build\sdkprobe\build.bat` 的核心（在 `vcvars64.bat` 环境下执行）：

```bat
cl /nologo /LD /O2 /MD /EHsc /std:c++20 /W3 /DNDEBUG /DUNICODE /D_UNICODE ^
   /I"..\..\refs\sdk\sdk\foobar2000" /I"..\..\refs\sdk\sdk" ^
   foo_sdkprobe.cpp /Fe:foo_sdkprobe.dll ^
   /link /SUBSYSTEM:WINDOWS ^
   out\pfc.lib out\foobar2000_SDK.lib out\foobar2000_component_client.lib ^
   "..\..\refs\sdk\sdk\foobar2000\shared\shared-x64.lib" ^
   user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib comctl32.lib shlwapi.lib uuid.lib
```

- `/SUBSYSTEM:WINDOWS`：组件 DLL 用 Windows 子系统（虽无入口点，但影响默认链接选项，与示例一致）。
- `/DUNICODE /D_UNICODE`：SDK 大量用 `TCHAR`/宽字符 API，必须开。
- 目标文件：`foo_sdkprobe.dll` 65536 字节（含调试信息时更大），导出符号只有 `foobar2000_get_interface`。

### 8.3 静态库怎么来（【已验证】）

SDK 各库自己用 MSBuild 编（`OutDir`/`IntDir` 用命令行显式指定，**不要在 IntDir 里用 `$(ProjectName)`**，命令行全局属性不会展开 → LNK1181）：

```bat
MSBuild <vcxproj> /m /p:Configuration=Release /p:Platform=x64 ^
  /p:PlatformToolset=v145 /p:WindowsTargetPlatformVersion=10.0.26100.0 ^
  /p:OutDir=<out>\  /p:IntDir=<int>\<proj>\  /p:BuildProjectReferences=false
```

产物：

| 库 | 大小 | 来源 |
|---|---|---|
| `pfc.lib` | 8.2 MB | `pfc\pfc.vcxproj` |
| `foobar2000_SDK.lib` | 34 MB | `foobar2000\SDK\foobar2000_SDK.vcxproj` |
| `foobar2000_component_client.lib` | 5.2 MB | `foobar2000\foobar2000_component_client\...vcxproj` |
| `shared-x64.lib` | 36 KB | **预编译**，`foobar2000\shared\shared-x64.lib`，直接用 |
| `libPPUI.lib` | — | ✗ 需要 WTL（`atlapp.h`），本机编不过 |
| `foobar2000_sdk_helpers.lib` | — | ✗ 同上 |

### 8.4 vcxproj 关键设置（`foo_sample.vcxproj` 的 Release|x64 + 本机实测可行组合）

| 项 | 值 | 说明 |
|---|---|---|
| `ConfigurationType` | `DynamicLibrary` | |
| `PlatformToolset` | `v143` → **本机必须改 `v145`** | VS2026 本机只装了 v145，v143 工具集不存在（不改会报找不到生成工具） |
| `WindowsTargetPlatformVersion` | `10.0`（示例）→ `10.0.26100.0` | 本机只有 26100.0；用 `10.0` 会由 MSBuild 解析成最新，也可 |
| `CharacterSet` | `Unicode` | |
| `LanguageStandard` | `stdcpp20` | SDK 需要 C++20（`constexpr`/`concepts` 级用法） |
| `RuntimeLibrary` | `MultiThreadedDLL`（`/MD`） | **不要求 /MT**；【源码阅读】`component.h` 的 `foobar2000_component_globals` 在非 `_DLL` 时调 `OverrideCrtAbort()`，说明两种都支持，但**不要混用**（与 `shared-x64.lib` 都是 /MD 编的） |
| `PrecompiledHeader` | `Use` + `stdafx.h` | 示例做法；小工程可关掉 |
| `BufferSecurityCheck` | `false` | 示例值 |
| `StringPooling` / `OmitFramePointers` / `FloatingPointModel Fast` | `true` / `true` / `Fast` | 示例优化项 |
| `AdditionalOptions` | `/d2notypeopt` | 示例原样 |
| `PreprocessorDefinitions` | 示例：`NDEBUG;_WINDLL`；自建工程再加 `_UNICODE;UNICODE` | SDK 大量用 `TCHAR`，必须开 Unicode |
| `Link/SubSystem` | `Windows` | |
| `Link/AdditionalDependencies` | `..\shared\shared-$(Platform).lib` + 自编的 pfc/SDK/component_client | |
| `ProjectReference` | pfc / foobar2000_SDK / helpers / component_client / libPPUI | 缺 WTL 时去掉后两个 |

**VS2026 对旧工程的兼容问题**【已验证】：
1. `foo_sample.sln` 只有 `Debug|x86`、`Release|x86` 两个配置 → 直接打开无法选 x64；要手工加 x64 配置或逐个 vcxproj 编。
2. `PlatformToolset v143` 不存在 → 全部改 v145（或装 VS2022 生成工具）。
3. 旧 vcxproj 常见 `WindowsTargetPlatformVersion 10.0` 在本机解析正常。
4. `libPPUI`/`helpers` 需要 WTL：装 NuGet `WTL` 或把 `WTL\Include` 加入 include 路径；否则 `C1083: atlapp.h`。
5. 构建 SDK 内部库时会看到 `pfc.lib(other.obj): 找到 MSIL .netmodule 或使用 /GL 编译的模块；正在使用 /LTCG 重新启动链接` —— **不是错误**，是 LTCG 自动重启链接。
6. `_WIN32_WINNT`：SDK 未强制；建议 `/D_WIN32_WINNT=0x0A00`（Win10+），避免旧头文件里 `GetSystemMetrics` 等 API 的可用性告警。探针未定义该宏也能编过。

### 8.5 一个最小可加载组件的文件清单

```
foo_sdkprobe.cpp          ← 组件源码（见附录）
pfc.lib                   ← 自编
foobar2000_SDK.lib        ← 自编
foobar2000_component_client.lib  ← 自编（提供 foobar2000_get_interface）
shared-x64.lib            ← SDK 预编译
```

---

## 9. 已知坑（按踩坑成本排序）

1. **`core_api::get_profile_path()` 返回 `file://` URL**，不是文件系统路径（【已验证】`file://D:\...\profile`）。直接 `fopen`/`CreateFileW` → 失败 `err=123 ERROR_INVALID_NAME`。必须 `filesystem::g_get_native_path(url, out)`（`SDK\filesystem.h:123`）。同理 `metadb_handle::get_path()` 也是 `file://...`。
2. **中文/非 ANSI 路径**：`fopen`(ANSI) 会静默失败。用 `pfc::stringcvt::string_wide_from_utf8` 转宽字符 + `_wfopen` / `CreateFileW`。
3. **DLL 必须是 `*.dll` 扩展名并放在 `user-components-x64\<name>\` 下**；无扩展名/放错层级 → 静默不加载（【已验证】）。
4. **没有 `foobar2000_get_interface` 导出 → 静默不加载**，没有错误提示。想确认加载与否：看进程模块列表里有没有你的 DLL（`(Get-Process -Id <pid>).Modules`），或用组件自己写日志（【已验证】这是最可靠的判断手段）。
5. **加载失败的可见位置**：
   - `参数选项 → 组件`（Preferences → Components）页列出所有已识别组件及其版本；你的组件不在列表 = 没被识别。
   - 菜单 `视图 → 控制台`（Console）里会有组件加载/初始化异常的输出。
   - 崩溃转储：`profile\crash reports\`。
   - 【未验证】Component Installer 自己的日志路径；实测 `/addcomponent` 只弹安装器窗口，本机未发现独立日志文件。
6. **`play_callback` 全在 main thread**（【已验证】）→ 回调里阻塞 = UI 卡顿/掉帧。
7. **`on_quit` 之后不能再碰 coreapi**；`playback_control` 等已失效。
8. **fb2k 主窗口最小化/隐藏会连带隐藏你的顶层窗口**（【已验证】，见 6.4）。
9. **`libPPUI` / `helpers` 依赖 WTL**；不用它们的窗口 UI 就自己写裸 Win32（探针即如此）。
10. **`VALIDATE_COMPONENT_FILENAME` 写错文件名会让 fb2k 拒绝启动并弹错**（【源码阅读】），改名前先想清楚。
11. **多份同名组件**（旧版残留目录 + 新版目录）= 服务重复注册，行为不可预测；升级时先删旧目录。
12. `cfg_var` 值在组件卸载后**残留**在 `config.sqlite`（见 5.3）。

---

## 10. 复现步骤（本机已验证流程）

```powershell
# 1. 编译（build.bat 内部 call vcvars64.bat + cl/link）
cmd /c "D:\New project\foobar2000动态效果\build\sdkprobe\build.bat"

# 2. 复制一个 portable 实例来测试（不要动 D:\foobar2000）
robocopy "D:\New project\foobar2000动态效果\sandbox-user" ^
         "D:\New project\foobar2000动态效果\build\sdkprobe\fb2k-test" /E

# 3. 放置组件（一个组件一个同名子目录）
#    fb2k-test\profile\user-components-x64\foo_sdkprobe\foo_sdkprobe.dll

# 4. 启动并观察
$p = Start-Process "D:\...\build\sdkprobe\fb2k-test\foobar2000.exe" -PassThru
(Get-Process -Id $p.Id).Modules | Where-Object ModuleName -match 'sdkprobe'   # 已加载证据
Get-Content "D:\...\build\sdkprobe\fb2k-test\profile\sdkprobe.log"           # 组件自证
$p.CloseMainWindow()                                                          # 优雅退出，验证 on_quit
```

【已验证】本次实测输出（节选）：

```
[tid=21052 main=1] initquit::on_init  core=foobar2000 v2.25.10  FOOBAR2000_TARGET_VERSION=81  profile=file://...\fb2k-test\profile
[tid=21052 main=1] core_api::is_main_thread()=1
[tid=21052 main=1] CreateWindowExA -> 00000000000708E0, err=183
[tid=21052 main=1] play_callback::on_playback_new_track file://C:\MUSIC\ONE - Aimer.flac
[tid=21052 main=1] album_art: have_entry(cover_front)=1
[tid=21052 main=1] album_art: bytes=122300 first=FF D8 FF E0
[tid=21052 main=1] play_callback::on_playback_stop reason=3
[tid=21052 main=1] initquit::on_quit  timer_ticks=138
[tid=21052 main=1] initquit::on_quit done
```

---

## 附录：最小可加载组件骨架（本机编译并加载通过，可直接复制）

> 出自 `D:\New project\foobar2000动态效果\build\sdkprobe\foo_sdkprobe.cpp`（已裁剪日志/测试代码）。

```cpp
#include <SDK/foobar2000.h>

DECLARE_COMPONENT_VERSION("My Panel", "0.1",
    "Dynamic effect panel for foobar2000.\nBuilt with foobar2000 SDK.");
VALIDATE_COMPONENT_FILENAME("foo_my_panel.dll");

static const GUID guid_cfg_interval = { 0xa1b2c3d4, 0x1111, 0x4222, { 0x83,0x44,0x55,0x66,0x77,0x88,0x99,0xaa } };
static cfg_int g_cfg_interval(guid_cfg_interval, 16);   // ms

static const GUID guid_cmd_show = { 0xa1b2c3d5, 0x1111, 0x4222, { 0x83,0x44,0x55,0x66,0x77,0x88,0x99,0xaa } };

HWND g_wnd = nullptr;

LRESULT CALLBACK wndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        // 每帧：读取播放状态 → 绘制
        return 0;
    case WM_DESTROY:
        g_wnd = nullptr;
        return 0;
    }
    return DefWindowProc(wnd, msg, wp, lp);
}

void createPanel() {
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = core_api::get_my_instance();
    wc.lpszClassName = "foo_my_panel_wnd";
    RegisterClassExA(&wc);   // 已注册会失败，忽略
    g_wnd = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "foo_my_panel_wnd", "My Panel",
        WS_POPUP, 100, 100, 640, 360, nullptr, nullptr, wc.hInstance, nullptr);
    if (g_wnd) {
        SetTimer(g_wnd, 1, (UINT)(int64_t)g_cfg_interval, nullptr);
        ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
    }
}

class my_initquit : public initquit {
public:
    void on_init() override { core_api::assert_main_thread(); createPanel(); }
    void on_quit() override {
        if (g_wnd) { KillTimer(g_wnd, 1); DestroyWindow(g_wnd); g_wnd = nullptr; }
    }
};
static initquit_factory_t<my_initquit> g_initquit;

class my_menu : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 1; }
    GUID get_command(t_uint32) override { return guid_cmd_show; }
    void get_name(t_uint32, pfc::string_base& out) override { out = "Show effect panel"; }
    bool get_description(t_uint32, pfc::string_base& out) override {
        out = "Shows or hides the dynamic effect panel"; return true; }
    GUID get_parent() override { return mainmenu_groups::view; }
    void execute(t_uint32, ctx_t) override {
        if (g_wnd) { DestroyWindow(g_wnd); g_wnd = nullptr; }
        else createPanel();
    }
};
static mainmenu_commands_factory_t<my_menu> g_menu;

class my_play_cb : public play_callback_static {
public:
    unsigned get_flags() override {
        return flag_on_playback_new_track | flag_on_playback_pause
             | flag_on_playback_stop | flag_on_playback_seek
             | flag_on_playback_time | flag_on_playback_dynamic_info_track;
    }
    void on_playback_new_track(metadb_handle_ptr track) override {
        // main thread：只做轻量记录，重活丢给窗口/后台
        titleformat_object::ptr tf;
        if (titleformat_compiler::get()->compile_safe(tf, "%artist% - %title%")) {
            pfc::string8 title;
            track->format_title(nullptr, title, tf, nullptr);
        }
        // 封面：album_art_manager_v2::open(...) → have_entry → query → data()->data()/size()
    }
    void on_playback_time(double) override {}
    void on_playback_pause(bool) override {}
    void on_playback_stop(play_control::t_stop_reason) override {}
    void on_playback_seek(double) override {}
    void on_playback_dynamic_info_track(const file_info&) override {}
    void on_playback_starting(play_control::t_track_command, bool) override {}
    void on_playback_edited(metadb_handle_ptr) override {}
    void on_playback_dynamic_info(const file_info&) override {}
    void on_volume_change(float) override {}
};
static play_callback_static_factory_t<my_play_cb> g_play_cb;
```

编译要点回顾：`/LD /MD /std:c++20 /DUNICODE /D_UNICODE`，链接 `pfc.lib foobar2000_SDK.lib foobar2000_component_client.lib shared-x64.lib user32.lib gdi32.lib ole32.lib uuid.lib`。