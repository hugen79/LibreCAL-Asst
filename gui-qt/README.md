# LibreCAL-Asst GUI（Qt 5.5.1 / Windows XP）

仿 LibreVNA 电子校准界面的独立程序：连接 E5071C 和 LibreCAL，逐点求解 12 项误差模型，
把系数写入仪器并验证。原生 exe，可在 Windows XP 到 Windows 11 上运行。

界面跟随系统语言自动切换中英文；exe 与窗口使用 LibreCAL 官方图标
（`resources/librecal.icns` / `librecal.svg`，取自 [jankae/LibreCAL](https://github.com/jankae/LibreCAL)）。

## 界面

![LibreCAL-Asst 主界面](../docs/figures/main-window-zh.png)

## 使用说明书

使用说明书分中文、英文两份，含界面截图与示意图：

| 语言 | Markdown | Word | PDF |
|---|---|---|---|
| 中文 | [md](../docs/LibreCAL-Asst-User-Manual-zh.md) | [docx](../docs/LibreCAL-Asst-User-Manual-zh.docx) | [pdf](../docs/LibreCAL-Asst-User-Manual-zh.pdf) |
| English | [md](../docs/LibreCAL-Asst-User-Manual-en.md) | [docx](../docs/LibreCAL-Asst-User-Manual-en.docx) | [pdf](../docs/LibreCAL-Asst-User-Manual-en.pdf) |

图片在 [`docs/figures/`](../docs/figures/) 中。发布包为 `LibreCAL-Asst.zip`（`deploy\` 目录的压缩包），其中也附有 Word 与 PDF 说明书。

## 两种交付形态

| 形态 | 文件 | 说明 |
|---|---|---|
| 文件夹部署 | `deploy\` 整个目录 | 解压即用，启动最快 |
| 单文件 | `librecal-asst-standalone.exe`（约 22 MB） | 双击即用，首次运行解压到 `%TEMP%\LibreCALAsst-<id>` |

单文件用「自解压启动器」实现：Qt 是共享构建，无法静态链接，所以 `launcher.exe` 把整个
`deploy` 目录附加在自己尾部（见 `launcher.cpp` 里的布局说明），运行时还原到临时目录再启动。
打包脚本是 `pack_standalone.py`。

## 为什么是 Qt 5.5.1

Qt 5.5.1 是最后一个提供 Windows XP 官方支持与预编译包的版本（VS2010/MinGW 4.9.2）。
静态部署不可行时采用**文件夹部署**：exe 加同目录的 Qt DLL，无需安装、无需 Python、
无需浏览器，双击即运行。

## 构建

```
set PATH=C:\Qt\Qt5.5.1\5.5\mingw492_32\bin;C:\Qt\Qt5.5.1\Tools\mingw492_32\bin;%PATH%
qmake librecal-asst.pro
mingw32-make -j4
windeployqt --no-translations release\librecal-asst.exe
```

产物在 `release\`（开发）与 `deploy\`（发布）。发布目录约 22 MB，只需要：

```
librecal-asst.exe          主程序
Qt5Core.dll Qt5Gui.dll    Qt 运行时
Qt5Widgets.dll Qt5Network.dll Qt5SerialPort.dll
libgcc_s_dw2-1.dll libstdc++-6.dll libwinpthread-1.dll
platforms\qwindows.dll    平台插件（必需）
imageformats\qico.dll     内嵌 ICO 窗口图标
```

`windeployqt` 默认会额外带上一批本程序用不到的文件：

- `libEGL.dll`、`libGLESV2.dll`、`D3Dcompiler_47.dll` —— Qt 的 ANGLE（Direct3D 上的
  OpenGL ES）后端。程序只用经典 QWidget，走 raster 绘制，从不创建 OpenGL 上下文；这是
  Qt 的默认渲染后端随部署带出来的，用 `windeployqt --no-angle --no-system-d3d-compiler`
  即可不带。
- `opengl32sw.dll`（15 MB 软件 OpenGL 回退）、`Qt5Svg.dll`、`iconengines\qsvgicon.dll`、
  `imageformats\qsvg/qjpeg/qgif/...`、`bearer\*`。窗口图标是 exe 资源和内嵌 ICO，
  不需要 SVG / JPEG。

最小部署可用：

```
windeployqt --no-translations --no-angle --no-system-d3d-compiler --no-opengl-sw release\librecal-asst.exe
# 再删除用不到的 SVG / 额外图片格式 / bearer 插件
```


图标由 `resources/appicon.rc` 嵌进 exe（资源管理器显示），`resources/icons.qrc` 提供窗口图标。

### 生成单文件

```
windres -I resources resources\appicon.rc -O coff -o launcher_icon.res
g++ -O2 -mwindows -static -static-libgcc -static-libstdc++ -s ^
    -o launcher.exe launcher.cpp launcher_icon.res
python pack_standalone.py
```

## 使用

界面自上而下分几块，与 LibreVNA 的校准对话框一致：

1. **仪器 (VNA)** — IP、SICL-LAN、VXI-11、Socket 端口；「读取仪器设置」读出点数/IFBW
2. **LibreCAL** — 串口与系数集
3. **校准项目** — 自动检测全部通道与端口，显示点数 / IFBW，边框颜色表示校准类型；运行时全部校准
4. **测量步骤** — 每个标准件的连接提示与实时状态（待测量 / 测量中 / 已测量 / 失败）
5. **运行日志** — 逐步输出，包括实测幅度、求解结果、每对直通的最差误差

「开始校准」前的「校验校准」默认开启；关闭可跳过校准后的复测，缩短约 30% 时间。

点「开始校准」前确认 LibreCAL 已插在本机 USB 口（软件会在下拉框里列出 VID:PID = 1209:4122 的串口）。

## 连接方式

程序按 **SICL-LAN → VXI-11 → 裸 socket** 顺序自动尝试，用第一个成功的：

| 方式 | 地址 | 面板要求 |
|---|---|---|
| SICL-LAN | `9,17`（`<服务器>,<GPIB地址>`） | 无 |
| VXI-11 | `inst0` | 无 |
| 裸 socket | 端口 5025 | `Telnet Server [ON]` |

本机连接把 IP 填 `127.0.0.1`，远程填仪器 IP 即可——同一份程序两种用法。

「读取仪器设置」在后台线程进行：地址不对时界面不会卡住，约 3–9 秒后显示「连接失败」并在
日志里记录原因。程序启动时按上次成功使用的地址自动读取，同样在后台进行。

扫描很慢时（例如 1601 点 / 30 Hz，每条 51 秒），校准 worker 会按实际扫描时间把链路 I/O
超时调整到约 `3 × sweep + 5 s`，否则 `TRIG:SING` / `*OPC?` 在等待整条扫描时会超时。

## VXI-11 实现要点

Qt 没有 VXI-11 客户端，[vxi11.cpp](vxi11.cpp) 用 `QTcpSocket`/`QUdpSocket` 手写了最小实现。
实机上踩到几个坑，都记录在代码注释里：

1. **端口映射器只认 UDP。** 这台 E5071C 对 TCP 的 `GETPORT` 返回端口 0，必须走 UDP 才能
   拿到真正的 VXI-11 端口（实测 49157）。
2. **应答可能跨多个记录分片。** 读 3960 字节的频率轴时，第一片只有部分数据，
   必须按 record marking 的 last-fragment 标志循环收完，否则长度字段会大于实际数据、
   解析出空结果。
3. **`Reader` 不能持有引用。** 读完 RPC 头后调用方会重新赋值源 QByteArray，
   引用会悬空；Qt 的隐式共享让这个错误表现为"静默返回空"，很难查。改为按值持有。
4. **`QString::arg` 的 `%1` 会顺序替换。** 读 `S21` 时写成 `"S%2%1".arg(pb).arg(pa)`
   会得到错误结果，必须统一用 `"S%1%2"` 再按顺序传参。

## LibreCAL 串口协议

与 ZeenkoVNA 的做法一致：

- 打开串口后断言 DTR/RTS 并等 200 ms，否则 CDC 栈不应答
- 命令以 CRLF 结尾，回显要跳过，`ERROR` 视为失败
- 切换标准件给 8 秒超时（继电器动作慢）；切换后的稳定等待：GUI 为 300 ms（E5071C）/ 900 ms（SNA），
  Python 驱动为 3 秒（直通 5 秒）
- 系数按索引逐点读：` :COEFFicient:NUMber? <set> <name>` 取点数，
  再 `:COEFFicient:GET? <set> <name> <i>` 逐行取（无 END 终止符）

## 实测结果

E5071C（固件 B.12.04，4 端口）+ LibreCAL 0.3.0，201 点 / IFBW 300 Hz：

| 端口数 | 系数数组 | 最差直通误差 |
|---|---|---|
| 2 端口 | 12 | 0.00013 |
| 4 端口 | 48 | 0.00063 |

4 端口的六对直通逐一验证：1-2 = 0.00045、1-3 = 0.00063、1-4 = 0.00016、
2-3 = 0.00028、2-4 = 0.00060、3-4 = 0.00033。与 Python 版（0.00037–0.0006）同级。

## 命令行验证

便于无人值守测试：

```
librecal-asst.exe --selftest <ip> 9,17                    # 连接与查询自检
librecal-asst.exe --selftest <ip> 9,17 --diag             # 打印各查询返回长度
librecal-asst.exe --selftest <ip> 9,17 --calibrate ^
    --ports 1,2,3,4 --points 201 --ifbw 300              # 跑完整校准
```

## 已知限制

- 隔离项（EX）写 0。实测泄漏 0.0002–0.005，代价可忽略。
- LibreCAL 的 FACTORY 系数覆盖约 9 kHz–8.5 GHz（本模块）；超出范围的扫描会被拒绝并提示。
- 切换标准件后等待 300 ms（E5071C）/ 900 ms（SNA），期间检查幅度是否合理；Python 驱动默认
  等待 3 秒（直通 5 秒）并在幅度异常时重试。

## 许可

本项目以 GPL-3.0 发布，见根目录 [LICENSE](../LICENSE)。GUI 使用的 LibreCAL 图标来自
[jankae/LibreCAL](https://github.com/jankae/LibreCAL)（同为 GPL-3.0）。
