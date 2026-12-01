# License and credits

The source code in this project is released under [GNU GPL v3](LICENSE). This repository is a community customization, not an official product of Microsoft, Windhawk, NetEase or Apple.

- Native taskbar discovery was adapted from **Dynamic Taskbar Transparency** by **11581**, GPL-3.0. [Pinned upstream source](https://github.com/ramensoftware/windhawk-mods/blob/c96bf5d1b4e2b26bde357541374fa13f46c1e7f7/mods/dynamic-taskbar-transparency.wh.cpp). The fork integrates custom geometry, animation, playback, and visual layers; original attribution is also retained in source.
- The preset selects [WindowGlass](https://github.com/ramensoftware/windows-11-taskbar-styling-guide/tree/main/Themes/WindowGlass) by **Nathaniel4JC**, and adds a rim and hover effects. The repository does not bundle the upstream theme's application code.
- The v0.8.0 x64 installation archive statically includes parts of the Rust standard library, built with the official Rust 1.91.1 GNU toolchain. The installation ZIP includes Rust's official standard-library copyright and license notices (`artifacts/RUST-LIBRARY-COPYRIGHT.html`). Corresponding library source is available in [rust-lang/rust at 1.91.1](https://github.com/rust-lang/rust/tree/1.91.1). The toolchain is not redistributed by this project.
- [Windows 11 Taskbar Styler](https://windhawk.net/mods/windows-11-taskbar-styler) and [Shell Flyout Positions](https://windhawk.net/mods/shell-flyout-positions) are external GPL mods by **m417z** and contributors, installed separately from Windhawk's official repository.
