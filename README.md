# Windows 11 Liquid Glass Taskbar

给 Windows 11 的 Windhawk 任务栏项目：浮动玻璃、窗口最大化时全宽、网易云播放时整条居中，切歌标题淡入，打开/关闭应用时玻璃宽度缓动。不是独立悬浮窗。使用其他 AI 安装时，把**仓库链接和 [AGENTS.md](AGENTS.md)** 发给它。

## 先确认兼容性

- 实机验证：Windows 11 **25H2 x64，26200.9974**；Windhawk **2.0.0-beta.1**、Windows 11 Taskbar Styler **1.11.2**、Shell Flyout Positions **1.3.1**、本地模组 **0.7.2**。其他 Windows 版本、ARM64、其他 Windhawk 版本没有实机验证。
- 下载 [Windhawk 2.0.0-beta.1 官方安装器](https://github.com/ramensoftware/windhawk/releases/tag/2.0.0-beta.1)，安装时**勾选 Development Tools**。本地模组要现场编译，不需要另装 Visual Studio；不要复制旧电脑的 DLL、注册表或 Windhawk 数据目录。首次运行可能需要网络获取与系统版本匹配的调试符号。
- 仅主屏幕底部任务栏。其他修改任务栏布局的模组（含同样使用 XAML Diagnostics 的模组）可能冲突，不要盲目同时开启。自用网易云桌面版是可选的，不装也可用玻璃动画；不会自动安装音乐客户端或改变播放。

## 安装（新电脑 / 尚未安装这三个模组）

下载并解压仓库 ZIP，或 `git clone` 后进入仓库。不要对远程脚本直接 `iwr | iex`。在 Windows PowerShell 运行：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Install.ps1 -Mode Inspect
```

核对 Windows/CPU、Windhawk 版本、开发工具和 `AffectedModsAlreadyInstalled`。若后者非空，走下面的手动安装，不覆盖既有设置。全新配置且同意安装时，打开**管理员** PowerShell，进入同一路径，运行：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Install.ps1 -Mode Install
```

已用同一台电脑上的独立空白 Windhawk 配置跑通 `StageDisabled`：本地模组重新编译、两个官方依赖按固定版本下载，两份主题配置写入后回读正确。这不等于在第二台电脑实机启用通过。

这里的参数只用于该次 PowerShell 进程，不修改系统执行策略。脚本固定依赖版本、先禁用编译和配置、随后启用；失败后可能留下已安装但禁用的模组。不要用重复执行来覆盖它们，检查报错后手动接续。自定义 Windhawk 安装目录可传 `-WindhawkRoot`（应包含 CLI、`windhawk.ini` 和默认布局的 Compiler）。

## 手动安装 / 已有 Windhawk 配置

1. 先备份现有 Taskbar Styler、Shell Flyout Positions 的设置。Beta CLI 的 `mod settings get <id> --json` 返回 `data.settings`；保存这个子对象到**本地私有** JSON 文件。还需要记录哪些模组原本启用。可用 `mod settings write <id> <backup.json> --dry-run` 检查、去掉 `--dry-run` 恢复。不能直接把完整 CLI 输出回写。
2. 在 Windhawk **Explore** 安装 [Windows 11 Taskbar Styler](https://windhawk.net/mods/windows-11-taskbar-styler) 1.11.2。只想保留自己的自定义样式：备份后在 Settings 选 **WindowGlass**，不加载整份配置；要复刻本项目主题：在 **Advanced → Mod settings** 中将 [taskbar-windowglass.json](presets/taskbar-windowglass.json) 的完整平面 JSON 粘贴到编辑区域并点 **Save**。这会替换此模组设置，不是追加。
3. 安装可选的 [Shell Flyout Positions](https://windhawk.net/mods/shell-flyout-positions) 1.3.1。Settings → **Action Center** → **Horizontal alignment** 设为 **Aligned to tray area**，Horizontal shift `0`。除非用户同意，不要覆盖已有开始菜单及通知中心位置。
4. 若还未装本项目，在 Windhawk 开启 **Developer mode → Create a new mod**。安装所需 Development Tools，用 [dynamic-glass-taskbar.wh.cpp](dynamic-glass-taskbar.wh.cpp) 的全部源码替换编辑器 `mod.wh.cpp`，点击 **Compile mod**，确认成功后启用。已有同 ID 的本地版本要先导出或保留其源文件，不要无备份覆盖。若 Windhawk 检测到别的同 ID 版本，停下来核对，不强制替换。

## 验证和回滚

- 确认 Windhawk 中 `local@dynamic-glass-taskbar` 0.7.2 已启用，Taskbar Styler 使用 WindowGlass。初次加载若未显示，先打开/关闭一个普通窗口触发任务栏原生布局；检查 Windhawk 日志。不要自动强制结束 Explorer 或禁用安全软件。
- 先还原主屏所有最大化窗口，启动并关闭一个测试应用：**玻璃外框**约 140 ms 缓动伸缩；Windows 原生按钮本身仍由系统布局，不会逐个做退出淡出。再最大化测试窗口，玻璃应全宽；还原应回到浮动状态。
- 播放网易云：紧凑模式整条胶囊居中，应用、托盘和时钟同移，音乐区在时钟右侧。暂停约 1 秒后收起，快速恢复不应闪收。切歌时网易云应用标题和右侧歌名短暂淡入；标题宽度本身仍由 Windows 决定。检查移动后的应用按钮、音乐下一首、托盘点击和 Win+A。
- 只有网易云通过 Windows 媒体会话提供有效时间轴时才显示进度；如果有匹配的本地 LRC 才同步歌词。可选 UTF-8 歌词路径：`%LOCALAPPDATA%\NeteaseMusicGlassCard\lyrics\歌手 - 歌名.lrc`。实测网易云 3.1.44.205670 未提供有效时间轴，不会生成假进度。不联网获取封面/歌词；封面来自 Windows 媒体会话。
- 要撤销，先在 Windhawk 禁用本地 `Dynamic Glass Taskbar`，确认原生任务栏恢复；随后只撤销为本项目安装的依赖或还原之前备份的设置/启用状态。不要卸载其他原来就在用的模组。日志、歌词、个人设置、截图和完整备份都不要提交到仓库。

## 源码与测试

C++20、WinRT/XAML、Windhawk。单文件已提交，普通安装不用生成；开发时运行 `build-dynamic-glass-source.ps1` 重新生成。使用 Windhawk Development Tools 的 `clang++.exe` 以 `-std=c++20` 编译并运行 `dynamic-glass-taskbar.test.cpp` 和 `dynamic-glass-music.test.cpp`。了解许可与署名见 [NOTICE](NOTICE.md)。
