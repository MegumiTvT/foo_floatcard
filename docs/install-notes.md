# 播放列表「行抬起」动画 —— 安装说明与参数

安装时间：2026-10-22 15:18（Asia/Shanghai）
安装位置：真实配置 `D:\foobar2000\profile`（不是测试实例）

## 做了什么

在 foobox 的 JS 播放列表面板（JSPlaylist）里，给「歌曲行」加了一个纯绘制的抬起动画：

| 触发 | 效果 |
| --- | --- |
| 切歌（任何来源：自动下一首、快捷键、按钮、点歌、拖动） | 当前播放行 上抬 6px → 保持 90ms → 落回 → 轻微回弹 1px，全程约 450ms |
| 鼠标悬停某行（含正在播放的那一行） | 该行上抬 3px，停留时保持；移开（含移到空白处/移出面板）平滑落回，约 230ms |
| 切歌动画进行中又悬停在播放行 | 先放完切歌动画，动画结束后再按悬停抬起 |

- 悬停检测由模块自己的定时器按光标坐标判断（不依赖皮肤是否重绘），所以"放上去偶尔不触发"不会发生；进入、离开、行→行切换都会立即起动画。

- 只改「绘制时的 y 偏移」，行高、行矩形、命中测试、点击/双击/多选、滚动、拖拽全都不变。
- 动画期间面板临时提高重绘频率（约 60fps），动画结束自动恢复，空闲不空转。
- 封面列、分组头、右侧信息和歌词面板都不受影响（封面不参与位移，这是按你之前的要求）。

## 改了哪些文件

1. `D:\foobar2000\profile\foobox\script\js_panels\rowanim.js`（新增，动画模块本体）
2. `D:\foobar2000\profile\foobox\script\js_panels\jsplaylist.js`（4 处插入，均有 `//>>> ROWANIM` 标记）
   - include 动画模块
   - 主定时器：动画期间加密重绘
   - `on_playback_new_track`：切歌时触发动画
   - `on_mouse_leave`：鼠标离开面板时悬停行落回
3. `D:\foobar2000\profile\foobox\script\js_panels\jsplaylist\WSHplaylist.js`（2 处，`//>>> ROWANIM` 标记）
   - 行 `draw()` 换成 `draw_raw()` + 位移包装
   - 折行（多行标题）绘制用未偏移坐标，保证行内相对位置不变

原始文件已备份在：`D:\foobar2000\profile\foobox\script\js_panels\_rowanim_bak\`
（`jsplaylist.js.20261022-151809.bak`、`WSHplaylist.js.20261022-151809.bak`）

## 卸载（两条命令都做，然后重启 foobar2000）

方式一：用脚本自动还原（推荐，幂等）

```powershell
C:\Users\32386\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe `
  "D:\New project\foobar2000动态效果\patch\apply.py" --profile "D:\foobar2000\profile" --unpatch
```

方式二：手工

1. 删除 `D:\foobar2000\profile\foobox\script\js_panels\rowanim.js`
2. 把 `_rowanim_bak` 里的两个 .bak 拷回上两级目录，改回原文件名（覆盖）
3. 重启 foobar2000

## 调参数

用记事本打开 `rowanim.js`，开头几行：

| 参数 | 当前值 | 作用 |
| --- | --- | --- |
| `RISE` / `HOLD` / `FALL` / `SETTLE` | 120 / 90 / 170 / 70 | 播放行抬起、保持、回落、回弹时长（毫秒），合计 450 |
| `PLAY_PEAK` | 6 | 播放行抬起高度（像素） |
| `HOV_RISE` / `HOV_FALL` / `HOV_PEAK` | 110 / 120 / 3 | 悬停抬起时长、回落时长、抬起高度（像素） |

改完保存，重开 foobar2000（或重载面板）生效。数值越大越明显；想更"弹"可以加大 `SETTLE` 后的回弹系数（`play_offset` 里 `0.18`）。

## 回退运行方式

- 想临时关掉：只能走上面的 `--unpatch`（没有运行时开关；脚本里没有 enable 标志）。
- 任何异常：按上面卸载步骤还原 .bak 即可，不会动你的播放列表、媒体库、配置。