# Dny Manager 3.0 · C++ 预览版

当前分支保留 Python 2.0 版。C++20 原型独立构建，界面使用 Slint 1.19 的 Material 标准组件、定制目录列表和明暗配色。左栏只读浏览已授权 Android 设备的 /sdcard，右栏从本机用户目录开始。点击文件夹进入，点击上箭头返回。右上角可以选择设备、切换简体中文与英语，以及切换浅色和深色主题。正常退出时保存语言和主题。

需要 CMake 3.24+、C++20 编译器、[Slint C++ SDK](https://github.com/slint-ui/slint/releases/tag/v1.19.1) 和 PATH 中的 adb。运行以下命令前先进入仓库根目录。

## Windows x64

本机使用 Visual Studio 2022 Build Tools。CMake 会查找当前用户目录下的 Programs/Slint-1.19.1（位于 LOCALAPPDATA 中）。其他安装路径可在配置命令末尾添加 -DCMAKE_PREFIX_PATH="SDK安装目录"。

```powershell
cmake -S . -B build/v3 -G "Visual Studio 17 2022" -A x64
cmake --build build/v3 --config Release --parallel
ctest --test-dir build/v3 -C Release --output-on-failure
.\build\v3\Release\dny.exe
```

运行时请将 slint_cpp.dll 放在 dny.exe 旁边。CMake 构建后会自动复制。

## Linux 和 macOS（待实机验证）

```sh
cmake -S . -B build/v3 -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/Slint"
cmake --build build/v3 --parallel
ctest --test-dir build/v3 --output-on-failure
./build/v3/dny
```

## 翻译与验证

- 默认界面使用简体中文。英文原文通过 Slint 的 `@tr` 标记，翻译位于 `native/lang/zh_CN/LC_MESSAGES/dny.po`。新语言还需加入语言菜单、C++ 语言映射和偏好设置。
- `--smoke-test` 检查中英文切换、本机列表及 Android 目录换行解析。
- `--ui-test` 需要图形桌面和已授权的 ADB 设备。启动窗口并检查两栏加载后退出。可另传一个输出路径保存 PPM 截图，截图可能包含设备和文件名，请勿提交。
- 预览版未迁移 Root 文件操作、传输、编辑、自动连接、手机动态配色和 MCP。需要这些功能时可继续运行根目录的 qml_ui.py。
