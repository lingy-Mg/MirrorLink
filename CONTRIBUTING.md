# 参与镜连开发

镜连专注于 Windows 上的 Android 设备连接、投屏、应用和文件管理。欢迎提交可复现的问题、兼容性信息和小范围改进。

## 提交反馈

在 [Issues](https://github.com/lingy-Mg/MirrorLink/issues) 搜索相似问题。报告故障时，请说明镜连和 Windows 版本、连接方式、操作步骤、期望与实际结果。如果只在特定系统出现，可提供 Android 版本和公开机型。

请遮挡序列号、IP、用户名、绝对路径和配对码。无需上传完整日志、APK、设备历史或个人文件。涉及安全风险的问题请走[私密报告渠道](SECURITY.md)。

## 本地构建

按 [README](README.md#从源码构建) 安装工具，在项目根目录的 PowerShell 7 中执行：

```powershell
.\build.ps1 -DeployDirectory "$PWD\artifacts\dev-install"
```

输出位于 `artifacts`。同版本内容变化时脚本会停止。需要更新已有本地包时，显式添加 `-ReplacePackage`，旧包和 ZIP 会移入 `artifacts/history`。不要覆盖已公开的版本。

## 提交改动

1. 从 `main` 创建分支。尽量让一次 PR 解决一个可独立说明的问题。
2. 保持 C++20、C++/WinRT 与 WinUI 3 结构，遵循 `.clang-format`。WinUI 翻译单元首先引用 `pch.h`。设备 I/O 放到后台执行，设备命令明确指定序列号。涉及安装、卸载等操作时显示作用范围并请求确认。
3. 说明实际完成的验证。构建会检查源码、编译、打包并逐文件核对部署。可选测试在 `tests`，按改动范围手动选择。请区分模拟结果和真实设备验证。
4. 用户可见的变化请同步更新文档。调整依赖时核对锁文件、发布清单和第三方许可。提交前检查 `git diff --cached`，排除构建产物、个人配置和设备信息。

镜连自有代码使用 [MIT 许可证](LICENSE)。引入第三方代码时请注明来源和许可。
