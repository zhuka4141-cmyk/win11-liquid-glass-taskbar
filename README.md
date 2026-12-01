# Windows 11 Liquid Glass Taskbar

给 Windows 11 的 Windhawk 任务栏项目：平时浮动，有符合条件的主屏最大化窗口时全宽。网易云播放时整条任务栏居中，音乐区在时钟右侧，共用同一块玻璃，不是独立悬浮窗。切歌标题淡入，应用打开或关闭时玻璃边缘缓动。让其他 AI 安装时，把安装包和 [AGENTS.md](AGENTS.md) 发给它。

## 版本和兼容性

- **v0.8.0** 使用 Rust 实现几何、动画、音乐布局、播放状态、时间轴、LRC；用 C++ 接入 Windhawk、Windows XAML 和 WinRT。安装包已包含 x64 Rust 静态库，目标机不需要 Rust，也没有单独运行的 Rust DLL。
- **v0.7.2** 是 C++ 回滚版。已有实机运行基线：Windows 11 **25H2 x64，26200.9974**；Windhawk **2.0.0-beta.1**、Taskbar Styler **1.11.2**、Shell Flyout Positions **1.3.1**。不要把 v0.7.2 的实机结果当成 v0.8.0 的 Explorer 验收。在目标 PC 上按下文验证。
- 自动安装只接受 **x64 / Windows 构建号 26200 / Windhawk 2.0.0-beta.1**。使用 [Windhawk 官方安装器](https://github.com/ramensoftware/windhawk/releases/tag/2.0.0-beta.1)，勾选 **Development Tools**；Windhawk 会在目标机把 C++ 接入层和已编译的 Rust 核心链接成一个模组。首次启用可能需要网络获取匹配的微软调试符号。不要复制旧电脑的模组 DLL、注册表或 Windhawk 数据目录。
- 仅针对主屏底部任务栏。没有验证 ARM64、其他系统/模组版本或和其他任务栏布局修改同时使用。网易云客户端是可选的，本项目不会安装或自动改变播放。

## 安装 v0.8.0（未安装这三个模组的电脑）

1. 解压 **`win11-liquid-glass-taskbar-v0.8.0-x64.zip`**，使用完整目录。GitHub 的自动生成源码 ZIP 不包含 Rust 库，不能直接执行 `Install`。如果没有 v0.8.0 安装 ZIP，用下文开发命令生成，或使用 [v0.7.2 正式发布包](https://github.com/zhuka4141-cmyk/win11-liquid-glass-taskbar/releases/tag/v0.7.2)。从可信来源下载并核对发布者提供的 ZIP SHA-256；包内清单可检测文件损坏，不能代替发布者验证。
2. 在解压目录运行只读检查，不要直接执行网上的 PowerShell 脚本：

   ```powershell
   powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Install.ps1 -Mode Inspect
   ```

3. 核对版本、架构、开发工具、`RustArtifact` 为 `x64 archive checksum verified`，且 `AffectedModsAlreadyInstalled` 为空。否则**不要自动安装**。全新配置且得到安装授权后，在**管理员** Windows PowerShell 的相同目录运行：

   ```powershell
   powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Install.ps1 -Mode Install
   ```

脚本先禁用安装并配置三个固定版本的模组，最后依序启用。如果中途失败，可能留下禁用的模组或已验证的链接库；不要重复执行来覆盖。`-Mode StageDisabled` 仅用于独立的便携 Windhawk 验证，不启用任何模组。必须显式用 `-WindhawkRoot` 指向可信的便携目录，使用标准相对路径 `AppData`、`Compiler`、`Engine\2.0.0`，不要通过联接或符号链接指向活动安装。不支持自定义 `AppDataPath` 的自动安装，请改用界面。执行策略参数只影响该次 PowerShell 进程。

安装脚本将链接库复制到 `<WindhawkRoot>\LiquidGlassTaskbar\0.8.0\<SHA-256>\`，并生成包含本机绝对路径的 Windhawk 源码。安装后的模组不在运行时读取该库；保留它可让 Windhawk 后续重新编译。不要把另一台电脑生成的源码（其中的路径不会匹配）或编译好的模组 DLL 拷过来。

## 已有 Windhawk 配置 / 回滚

- 如果检查发现相关模组，先停止，不要用自动安装覆盖。备份本地模组源码、相关模组设置和启用状态。Beta CLI 的 `mod settings get <id> --json` 返回 `data.settings`；只保存这个子对象到本地私有 JSON。用 `mod settings write <id> <backup.json> --dry-run` 检查，去掉 `--dry-run` 才实际写入。
- 手动升级前先获得用户同意。已有 [Taskbar Styler](https://windhawk.net/mods/windows-11-taskbar-styler) 可以保留自定义设置，只选 **WindowGlass**，或备份后使用 [项目预设](presets/taskbar-windowglass.json) 整份替换。已有 [Shell Flyout Positions](https://windhawk.net/mods/shell-flyout-positions) 的 **Action Center** 设为 **Aligned to tray area**，shift `0`，不必覆盖其他位置。用安装包中的匹配静态库，在本机固定路径上执行 [源码生成脚本](build-dynamic-glass-source.ps1)（`-RustArchive` 指向该库，`-OutputPath` 指向新的 `.wh.cpp` 文件）；通过 Windhawk 开发者界面在原有本地模组备份后编译，不并行启用两个版本。不要从未验证的路径编译库。
- 要撤销，先在 Windhawk 禁用本地 `Dynamic Glass Taskbar`，确认原生布局恢复。要回到 v0.7.2，用备份源码，或用项目保留的 [v0.7.2 单文件源码](dynamic-glass-taskbar.wh.cpp) 在 Windhawk 开发者界面替换并编译。全新配置也可对 [安装脚本](scripts/Install.ps1) 明确使用 `-Legacy`，此模式不需要 Rust 产物，也不覆盖已有模组。只恢复本项目改过的设置，不卸载其他预先存在的模组。不自动重启 Explorer，不更改安全设置。

## 在目标机上验证

- 确认 `local@dynamic-glass-taskbar` 版本、启用状态和 WindowGlass 主题。加载后若未显示，可先打开/关闭普通窗口触发原生布局，再看 Windhawk 日志。
- 还原主屏上的最大化窗口，启动/关闭一个普通应用：玻璃边缘约 140 ms 缓动伸缩，原生按钮不逐个做退出动画。把窗口最大化、再还原，检查全宽与浮动切换。
- 得到播放测试许可后，检查网易云播放时整条胶囊居中，时钟右侧显示歌曲，切歌标题淡入；暂停约 1 秒收起，快速恢复不闪收。检查移动后的原生应用按钮、托盘点击、`Win+A` 和下一首。完成后恢复播放状态。
- 只显示已有的真实时间轴；有匹配的本地 UTF-8 LRC 才同步歌词。路径：`%LOCALAPPDATA%\NeteaseMusicGlassCard\lyrics\歌手 - 歌名.lrc`。网易云 3.1.44.205670 在旧版实机上未提供有效时间轴；没有时间轴时不模拟进度或歌词。封面来自 Windows 媒体会话，不在线抓取歌词。

## 开发、测试、构建安装包

源代码构建环境是 x64 Windows，需要 [Rustup](https://rustup.rs/) 和 Rust **1.91.1** GNU 工具链（仅开发时需要）。在根目录运行：

```powershell
rustup toolchain install 1.91.1-x86_64-pc-windows-gnu --profile minimal --component rustfmt --component clippy
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Release.ps1
```

构建脚本显式使用 GNU 工具链，不修改电脑的默认 Rust 工具链。它会先跑 Rust 测试，再生成 `dist` 下的 ZIP；Rust crate 无第三方 Cargo 依赖。发行包不含用户设置、日志或机器专用路径。ZIP 的文件时间戳可能不同，不保证两个 ZIP 逐字节一致。

- [Rust 核心](rust-core/Cargo.toml)；进入 `rust-core` 后运行 `cargo test --locked --offline` 和 `cargo clippy --locked --offline --all-targets -- -D warnings`。
- [C++ C ABI 适配](dynamic-glass-rust.h)；在仓库根使用 Windhawk Development Tools 的 `clang++.exe --target=x86_64-w64-windows-gnu -std=c++20 -O2 -static` 编译 [跨语言验收](dynamic-glass-rust.test.cpp)，另传入 `libliquid_glass_core.a -lkernel32 -lntdll -luserenv -lws2_32 -ldbghelp`，运行产物。两组旧版 C++ 源码测试保留作为行为基准，不参与 v0.8 模组编译。
- 成功编译或禁用暂存不等于 Explorer 已验收；不要跳过目标机的交互核验。许可与署名见 [NOTICE](NOTICE.md)。
