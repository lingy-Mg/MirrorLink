# 第三方组件

镜连调用未修改的官方 scrcpy 发行文件。发布包中 `tools/LICENSE.txt` 为官方包携带的 Apache 2.0 许可。

| 组件 | 来源与许可 |
|---|---|
| scrcpy 5.0.1 / server | [Genymobile/scrcpy](https://github.com/Genymobile/scrcpy/tree/v5.0.1)，Apache-2.0 |
| ADB、AdbWinApi、AdbWinUsbApi | [Android Open Source Project](https://android.googlesource.com/platform/packages/modules/adb/)，随官方 scrcpy 包提供；Apache-2.0 等上游许可 |
| FFmpeg DLL | [FFmpeg](https://ffmpeg.org/legal.html)，以该官方构建配置及上游 LGPL/GPL 条款为准；源码与构建脚本见下方 |
| SDL3 | [SDL](https://github.com/libsdl-org/SDL)，zlib |
| libusb | [libusb](https://github.com/libusb/libusb)，LGPL-2.1-or-later |
| Windows App SDK / WinUI 3 | [Microsoft Windows App SDK](https://github.com/microsoft/WindowsAppSDK)，NuGet 包内的 Microsoft 许可条款；共享运行库由微软提供 |
| C++/WinRT | [Microsoft cppwinrt](https://github.com/microsoft/cppwinrt)，MIT |
| WebView2 Core 部署文件 | 随 Windows App SDK 构建输出，微软分发许可；本应用不创建 WebView2 控件 |

scrcpy 官方下载：[v5.0.1 Windows x64](https://github.com/Genymobile/scrcpy/releases/tag/v5.0.1)。固定归档 SHA256：

`b12a2c4ee8be317422451fc7dcf8ee20a71b5ea7ef9ad73ddd825a25316227a5`

上游的 [发行构建脚本](https://github.com/Genymobile/scrcpy/tree/v5.0.1/release) 记录所用依赖源码与构建选项。随包 DLL 保持原样，独立放在 tools 目录，未静态链接进镜连。

本地 `licenses` 目录保留直接使用的 Microsoft NuGet 许可文件及上游许可文本。对外再次分发时，应一并保留这些许可、原始下载来源及对应版本的源码获取信息。


APK 资源读取新增以下原生依赖，静态链接到主程序和 `MirrorLink.ApkIcons.dll`，没有新增 .NET 或 Java 运行时依赖：

| 组件 | 来源与许可 |
|---|---|
| miniz 3.1.0（仅 tinfl 解压） | [richgel999/miniz](https://github.com/richgel999/miniz/tree/3.1.0)，MIT，文本见 `licenses/miniz-3.1.0.txt` |
| libwebp 1.6.0（仅解码器） | [webmproject/libwebp](https://github.com/webmproject/libwebp/tree/v1.6.0)，BSD，许可与专利授权见 `licenses/libwebp-1.6.0.txt`、`licenses/libwebp-PATENTS.txt` |

原始源码随 `third_party` 保留；libwebp 的 `src/webp/config.h` 是本项目禁用可选 SIMD / 线程的解码器构建配置。Android 二进制资源格式依据 [AOSP ResourceTypes.h](https://android.googlesource.com/platform/frameworks/base/+/refs/heads/main/libs/androidfw/include/androidfw/ResourceTypes.h) 实现，未复制其解析器代码。矢量绘制使用系统 Direct2D / WARP，PNG / JPEG 使用系统 WIC。
