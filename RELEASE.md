# 构建、产物与 GitHub 发布规范

## 固定目录

所有生成文件集中到源码根目录的 `artifacts`，整个目录不进入 Git，也不进入 GitHub 源码压缩包。

| 位置 | 用途 | 保留策略 |
| --- | --- | --- |
| `artifacts/build/` | 编译、生成代码、NuGet 项目还原文件、核心测试程序 | 可重建；按需清理 |
| `artifacts/cache/` | 固定版本的第三方下载包 | 每次使用前校验固定 SHA256 |
| `artifacts/packages/MirrorLink-<版本>-win64/` | 可解压运行的完整发布目录 | 按版本保存；不自动清理 |
| `artifacts/archives/MirrorLink-<版本>-win64.zip` | 对外分发压缩包 | 按版本保存；不自动清理 |
| 同目录的 `.zip.sha256` | 压缩包校验值 | 与 ZIP 一起发布 |
| `artifacts/logs/<时间>-<唯一编号>/` | 每次构建、测试输出 | 默认清理候选为 14 天前 |
| `artifacts/tests/` | 本地模拟、APK 和打包回归数据 | 可重建；不对外分发 |
| `artifacts/staging/<唯一编号>/` | 新建的干净打包工作目录 | 正常结束或失败时清理；异常退出后可手动清理 |
| `artifacts/history/` | 显式替换同版本时保存的旧包和旧 ZIP | 默认保留，需显式选择清理 |
| `artifacts/legacy/<时间>-<唯一编号>/` | 迁移前的 `dist*`、`发布版`、`.work`、旧 ZIP 和日志 | 保留原文件及迁移哈希记录，不视为当前发布包 |
| `artifacts/latest.json` | 最近一次完成部署的包、ZIP 和目标位置 | 本机报告，允许含本机路径，不进入发布包 |
| `artifacts/install/` | 新克隆项目的默认运行目录 | 每次打包后部署，目录名不随版本改变 |
| `<部署目录名>.backups/` | 部署前被替换的文件 | 与部署目录同级，独立保留 |

禁止新建根目录 `dist-版本号`、`发布版` 或 ZIP，也不要把测试结果重定向到源码根目录。

## 日常构建

需要 PowerShell 7、Visual Studio C++ / WinUI 工具、Windows SDK 10.0.26100、Python 3 和 NuGet 网络访问。

要长期部署到另一个目录，可在源码根目录运行 `git config --local mirrorlink.deployDirectory "<绝对路径>"`。配置仅对当前工作副本生效，用 `git config --local --unset mirrorlink.deployDirectory` 恢复默认值。本次构建的 `-DeployDirectory` 或单独部署的 `-Destination` 优先。只有目标与配置的项目外固定目录一致时，才会更新已有 APK 关联。

```powershell
pwsh -File .\build.ps1
```

日常构建检查源码、还原依赖、编译 Release x64，再打包、校验文件清单和 ZIP、备份并部署。部署失败不会更新 `latest.json`。本机和 GitHub 工作流都不编译或执行测试。旧命令中的 `-SkipTests` 参数已移除。

`-BuildRoot`、`-Destination`、`-ArchiveDirectory` 支持自定义输出。项目内自定义路径必须位于 `artifacts`；项目外可指定独立目录。输出不得覆盖源码、驱动器根目录、互相嵌套或经过目录链接。`-DeployDirectory` 用于明确指定其他部署位置及 CI 隔离验收。`-Rebuild` 可解决 PCH / LTCG 缓存不一致。

只重新打包已有编译结果时：

```powershell
pwsh -File .\scripts\package.ps1
```

此命令也会执行部署。发布目录中的 `release.json` 记录产品、版本、架构、共享运行库和 scrcpy 来源哈希；`SHA256SUMS.txt` 覆盖其余每个文件。外层 ZIP 只包含一个 `MirrorLink-<版本>-win64` 文件夹，并附带独立校验值。稳定 ZIP 时间戳让相同输入在同一压缩环境下重复打包得到相同字节；不承诺不同编译器环境生成相同 EXE。

## 版本和覆盖保护

唯一版本来源为 `src/Version.h` 的 MAJOR / MINOR / PATCH。资源文件版本、“关于”文字、包目录、ZIP 和 Git 标签均由此派生；更新版本时同时维护 README 标题和 CHANGELOG。

已有同版本包内容完全一致时复用；内容不同时默认拒绝覆盖。正式发版应递增版本号。确实需要替换同版本的本地包时：

```powershell
pwsh -File .\build.ps1 -ReplacePackage
```

旧内容先整体移入 `artifacts/history`，不会静默删除。非镜连包目录即使指定此开关也不能替换。已经公开的 GitHub Release 资产不覆盖，修正后使用新版本。

## 包内容和部署

`packaging/release.json` 是运行文件、第三方工具、文档和许可的明确清单。增减依赖时同步修改清单、固定版本和下载 SHA256。编译目录多出的 DLL 不会自动进入包，缺少必要文件则打包失败。`assets/mirrorlink-packages.dex` 和 `assets/qq-group.png` 均随源码跟踪，常规构建不需要 JDK 或二维码生成工具。

发布包只带运行文件、README、CHANGELOG、型号来源、第三方说明和许可。开发验收记录、构建日志、测试结果、PDB、测试 APK、设备地址、图标缓存、配置、配对数据和密钥不进入发布包。

```powershell
. .\scripts\Release.Common.ps1
$name = "MirrorLink-$(Get-ReleaseVersion)-win64"
.\scripts\verify-package.ps1 -Package ".\artifacts\packages\$name" -Archive ".\artifacts\archives\$name.zip"
.\deploy.ps1 -Source ".\artifacts\packages\$name"
```

部署前重新核对发布清单；备份被替换文件并核对备份哈希，复制后逐文件核对 SHA256。保留运行目录中不属于本包的文件。已有 APK 关联只在固定目录部署时更新，其他隔离部署不修改关联，不修改 Windows 受保护的 UserChoice。主程序或 Shell 扩展被占用时先关闭使用它的程序再重试；仅目录内 ADB 文件被锁定时，才按既有授权核对路径并结束该目录的 ADB。部署报告 `.mirrorlink-deployment.json` 区分清单验证、落地验证和更新时间。旧包没有 `release.json` 时必须人工检查后显式指定 `-AllowLegacyPackage`。

部署中途发生 I/O 错误会报告备份位置，不能据此声称更新成功；恢复时从该备份恢复被替换文件。不会自动删除旧版本遗留文件，避免误删用户文件；干净环境验收使用新建目录。

## Git 与 GitHub

- `.gitignore` 排除整个 `artifacts`、旧产物路径、压缩包、编译文件、IDE 缓存、测试 APK、日志、设备数据及常见密钥；保留 DEX、ICO、许可、第三方源码和 NuGet 依赖锁。
- `.gitattributes` 声明文本换行和二进制资源；`export-ignore` 控制 `git archive` 的源码导出。源码包与可运行 ZIP 是不同交付物。
- `python scripts/check-repository.py` 检查根目录污染、Git 已跟踪产物、包清单、版本说明和必要依赖锁。已有文件即使新增忽略规则也不会自动从 Git 历史或索引移除，需要先审查再取消跟踪。
- NuGet 的 `src/MirrorLink.packages.lock.json` 跟踪直接及传递依赖，CI 使用锁定还原；依赖升级后本地还原、审查锁文件变化并重新构建。
- `.github/workflows/ci.yml` 对分支推送、PR 和手动执行进行编译、打包检查及隔离部署。CI 只向 `artifacts/ci-install` 部署，不使用个人固定目录，不接触真实 Android 设备。
- 只有推送 `v<当前版本>` 标签且所有检查通过后，独立发布任务才能获取写权限，下载已验证产物、重新验包并创建 GitHub Release 草稿。分支构建的 Actions 产物保留 14 天。Actions 和 Release 只上传明确命名的 ZIP 和校验文件，构建失败时查看对应任务的控制台输出。
- 使用 GitHub 提供的临时 `GITHUB_TOKEN`，不写入凭据文件；PR 没有 Release 写权限。Dependabot 每月检查 Actions 与 Python 测试依赖。
- Actions 固定到经过官方发行页核对的完整 commit SHA；升级通过依赖更新审查，不依赖可移动的主版本标签。

在 [lingy-Mg/MirrorLink](https://github.com/lingy-Mg/MirrorLink) 核对主分支构建后，给同一提交推送与 `src/Version.h` 对应的 `v<版本号>` 标签。检查 [发布草稿](https://github.com/lingy-Mg/MirrorLink/releases) 的版本说明、MIT 和第三方许可、ZIP 与校验文件，再公开稳定版供公告的「下载最新版」入口使用。

工作流权限和产物保留规则依据 [GitHub 工作流语法](https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-syntax) 与 [GitHub 产物文档](https://docs.github.com/en/actions/tutorials/store-and-share-data)。

## 历史迁移与清理

```powershell
pwsh -File .\scripts\organize-artifacts.ps1          # 预览
pwsh -File .\scripts\organize-artifacts.ps1 -Apply   # 迁移并核对哈希
pwsh -File .\scripts\clean.ps1                       # 预览 14 天前的可重建产物
pwsh -File .\scripts\clean.ps1 -Apply
pwsh -File .\scripts\clean.ps1 -Scope Cache -OlderThanDays 0 -Apply
```

清理会获取构建与打包锁，拒绝在任务运行时删除文件；检查解析后的绝对路径和目录链接。默认不删除 `packages`、`archives`、`history`、`legacy` 或固定部署及其备份。只有显式选择 `History` / `Legacy` 才将旧归档列为清理候选；这些数据删除后不能通过重新编译恢复，应先自行备份。

## 可选测试

测试源码保留在 `tests`，可按需单独运行。需要 `CoreTests.exe` 时，可在 Visual Studio 开发者 PowerShell 中执行 `msbuild tests\CoreTests.vcxproj /p:Configuration=Release /p:Platform=x64`。结果位于 `artifacts/build/tests`。
