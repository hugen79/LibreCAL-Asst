# LibreCAL-ENA 电子校准软件 使用说明书 / User Manual

> 本文件包含完整的中文与英文说明。English version starts in Part 2.

## Part 1 · 中文

# LibreCAL-ENA 电子校准软件 使用说明书

## 图形界面版 · E5071C / Siglent SNA5000X 系列

*版本 1.0 · 2026 年 12 月*


## 1  概述

LibreCAL-ENA 用 LibreCAL 电子校准件对矢量网络分析仪（VNA）做逐点校准：软件控制模块切换 OPEN / SHORT / LOAD / THRU 标准，读出每个频率点上 VNA 的原始测量值，结合模块自带的 FACTORY 参考数据逐点求解 VNA 的误差模型，再把误差系数写入 VNA，由 VNA 自己修正后续测量。

本说明书适用于图形界面版（librecal-gui.exe）。项目同时提供 Python 命令行版本，用法见仓库 README。

主要特点：

- 自动识别仪器类型（E5071C 系列 / Siglent SNA5000X 系列）；
- 自动检测测量通道、各通道的端口与扫描设置，无需手动选择端口；
- 每个通道独立校准：每个通道有自己的扫描与校准系数；
- 按通道能测量的最大能力自动选择校准类型：完整 SOLT、单端口、响应（直通）、增强响应（反射 + 传输）；
- 可选在写入后验证结果；
- 中文 / 英文界面自动跟随系统语言；
- 读取仪器在后台线程中进行，地址错误时界面不阻塞；
- 校准过程中可随时停止。


### 支持的仪器（实机验证）

| 仪器 | 固件 / 配置 | 端口 | 状态 |
|---|---|---|---|
| Agilent / Keysight E5071C | B.12.04，9 通道 / 9 迹线配置 | 最多 4 | 已实机验证 |
| Siglent SNA5026X-E | V1.0.0.2.15.R2 | 2 | 已实机验证 |

其他型号与端口选件未验证。AV3629A 等设备只能测量、不能写入校准系数，说明见仓库 docs 目录。


## 2  运行环境与文件

- 操作系统：Windows XP 至 Windows 11（Qt 5.5.1 构建）。
- 交付形式：Librecal-ENA-GUI.zip。解压后运行 librecal-gui.exe；exe 依赖同目录的 Qt DLL 和 platforms/qwindows.dll，请整体解压，不要只复制 exe。
- 不需要安装 Python、浏览器或驱动（LibreCAL 为 USB CDC 串口设备）。
- 界面语言跟随系统区域设置：中文区域显示中文，其他显示英文。

硬件连接：

- 电脑通过 LAN 连接 VNA；
- LibreCAL 模块通过 USB 连接电脑，模块的射频端口连接到 VNA 要校准的测试端口（2 端口或 4 端口，取决于模块配置）。


## 3  连接 VNA

在窗口顶部“仪器 (VNA)”区填写：

| 字段 | 默认值 | 说明 |
|---|---|---|
| IP 地址 | 127.0.0.1 | VNA 的 IP（本机或远程） |
| SICL-LAN | 9,17 | SICL-LAN 设备名，形如 <服务器>,<GPIB地址>；E5071C 实测为 9,17 |
| VXI-11 名称 | inst0 | VXI-11 设备名 |
| Socket 端口 | 5025 | 裸 socket 端口；E5071C 需在面板开启 System > Misc Setup > Network Setup > Telnet Server [ON] |

点击“读取仪器设置”。程序依次尝试 **SICL-LAN → VXI-11 → 裸 socket**，使用第一个成功的传输方式。成功后信息栏显示型号、端口数、传输方式与通道数。

- 读取在后台线程中进行。地址错误时窗口不会卡住，约 3–9 秒后在信息栏显示“连接失败”，并在日志中记录原因。
- 成功使用的 IP 会被记住，下次启动自动尝试读取。
- 读取不会向仪器写入任何内容。


## 4  界面说明

界面自上而下分为五块：

1. **仪器 (VNA)**：IP 与各传输参数、“读取仪器设置”按钮、仪器信息。读取期间该按钮禁用。
2. **LibreCAL**：串口（自动列出 VID:PID = 1209:4122 的设备）、系数集（FACTORY）、刷新串口按钮、模块信息与温度状态。
3. **校准项目（自动检测：所有通道与端口，运行时全部校准）**：每个待校准通道一行，包含通道号、校准级别、端口、点数、IFBW、频率范围；行的边框颜色表示级别（见第 6 节）。下方依次有 LibreCAL 温度提示、两个复选框和两个按钮：
     - “温度未稳定也允许校准”：温度未稳定时默认禁止开始校准；
     - “校验校准”（默认开启）：校准后复测并给出最差误差，关闭可节省约 30% 时间；
     - “开始校准”“停止”，以及结果标签。
4. **测量步骤**：本次运行的步骤表（编号、校准项目、连接、状态：待测量 / 测量中 / 已测量 / 失败）。
5. **运行日志**：实时记录读取、求解结果、系数写入、验证误差等。

端口全部自动检测，没有手动勾选项。


## 5  准备仪器

软件使用仪器当前的设置，不会修改扫描参数。校准前请在 VNA 上确认每个待校准通道的：

- **测量迹线（S 参数）**：软件根据每条通道的迹线（以及已声明的校准类型）推断它涉及的端口；
- **频率范围、点数、IFBW**：校准系数与扫描网格绑定，点数或频率范围改变后必须重新校准；
- **频率范围**：必须在 LibreCAL 模块系数覆盖范围内（本模块 FACTORY 系数约 9 kHz–8.5 GHz，以实际首末频点为准）。超出时软件会拒绝并给出提示；
- **端口连接**：校准需要的每个端口都必须接上模块；没有响应的端口会被跳过并在日志中说明；
- 校准期间不要改动仪器设置，也不要同时从其他程序控制仪器。

仪器特定说明：

- **E5071C（ENA）**：屏幕上的通道由窗口布局决定（例如 D12_33 表示通道 1、2、3）；程序校准所有显示通道以及当前活动通道。每条通道的端口由其迹线和已声明的校准类型确定，校准类型为该通道端口范围内的完整 SOLT。
- **Siglent SNA5000X**：通道通过独立 socket 探测（没有迹线的通道也能发现）；每条通道能测量哪些参数由仪器实际应答决定。若通道能测反射和传输（如 S11 + S21），使用增强响应校准；若只能测传输，则使用响应（直通）校准。


## 6  校准类型与颜色

每个通道行的边框颜色表示本次运行所选用的校准方式，由程序自动决定：

| 颜色 | 级别 | 校准类型 | 含义与适用条件 |
|---|---|---|---|
| 蓝 | 3 | 增强响应（ERES） | 通道能测一个端口的反射和一个方向的传输（如 S11、S21）。写入该端口 ED/ES/ER 与该方向 ET，两者同时生效。其他参数（如 S12、S22）不在该通道的测量范围 |
| 绿 | 2 | 完整 SOLT（SOLTn） | 对通道涉及的全部端口做 OPEN/SHORT/LOAD 及两两直通；n 端口写入 3n + 3n(n−1) 个系数数组（2 端口 12 个，4 端口 48 个） |
| 黄 | 1 | 单端口 SOLT1 | 该通道只涉及一个端口的反射 |
| 橙 | 0 | 响应（直通）校准 | 该通道只能测传输：写入 ET = 测量/参考，仪器按 ET 归一化（已验证） |

说明：

- 反射项每端口 3 个（ED/ES/ER）；传输项每对有向端口对 3 个（EL/ET/EX）；本软件 EX 写 0（实测泄漏 0.0002–0.005，影响可忽略）。
- 一个通道同一时刻只能应用一种校准类型：E5071C 上同时写入 SOLT1 和 ET 时，ET 会被保存但不会被应用（实测）。需要同时校正反射和传输时使用增强响应。
- 在 E5071C 上，手动缩小校准类型会清除被删除端口的系数，再扩回时这些系数会变成单位值。不要手动修改已写入的校准类型；要变更端口请重新运行校准。


## 7  操作流程

1. 连接硬件并开机。
2. 在 VNA 上设置好各通道的迹线与扫描（点数、IFBW、频段）。
3. 在软件中填写 IP，点击“读取仪器设置”，确认仪器信息与“校准项目”列表。
4. 确认 LibreCAL 串口、系数集（FACTORY）与温度状态。温度未稳定时请等待，或勾选“温度未稳定也允许校准”。
5. 点击“开始校准”。检测到多个通道时会弹窗列出将依次校准的通道，确认后开始。
6. 校准自动进行：模块自动切换各标准件，软件读取、求解、写入系数并（默认）验证；步骤表实时显示进度。不要触碰仪器、模块或射频连接。
7. 完成后结果标签显示“校准完成”，日志给出每个通道的结果与最差误差；可点击“停止”随时中止。
8. 如果某个端口或通道被跳过，日志会说明原因；排除问题后重新运行即可。

**注意**：LibreCAL 电子校准模块会自动切换 OPEN/SHORT/LOAD/THRU，操作者不需要手动更换标准件；只需保证模块的射频端口正确、可靠地连接到 VNA 测试端口。


## 8  校准过程说明（了解即可）

1. 读取并保存仪器状态（扫描、迹线参数与条数、触发模式与范围、活动通道、校正开关等）。
2. 为加快测量，E5071C 在校准期间临时只保留一条迹线、只触发当前通道，并把当前通道设为活动通道；结束后全部恢复。
3. 每个端口依次测量 OPEN/SHORT/LOAD，逐点求解 ED/ES/ER。
4. 对每一对端口测量直通，逐点求解 EL/ET/EX（EX = 0）。
5. 写入系数（:CORR:COEF），保存（:CORR:COEF:SAVE），打开校正（:CORR:STAT 1）。
6. 可选的验证：再次测量标准件/直通，与 LibreCAL FACTORY 参考数据比较，给出最差误差。
7. 结束后恢复之前保存的仪器状态；校准成功后校正开关保持打开。
8. 系数保存在 VNA 中，之后不再依赖本软件运行。


## 9  命令行模式

同一个 exe 支持无人值守测试。可用 --log <文件> 输出；环境变量 LIBRECAL_LOG=<文件> 可保存 GUI 运行日志。

```
librecal-gui.exe --host <IP> --dump-plan --log plan.txt
    只读取仪器并打印检测到的校准计划，不写入仪器。

librecal-gui.exe --host <IP> --run-plan --log run.txt
    读取并直接按计划执行校准（无交互、自动确认）。

librecal-gui.exe --selftest <IP> 9,17
    连接仪器与 LibreCAL，查询关键 SCPI（型号、端口数、点数等）。

librecal-gui.exe --selftest <IP> 9,17 --diag
    打印诊断查询返回（含通道列表）。

librecal-gui.exe --selftest <IP> 9,17 --calibrate --ports 1,2 --points 201 --ifbw 300
    直接运行一次校准（自检用）。
```

--run-plan 使用仪器当前设置，会写入系数并打开校正，请先确认仪器状态。


## 10  常见问题

| 现象 | 可能原因 | 处理 |
|---|---|---|
| 读取后显示“连接失败” | IP / 网络错误；仪器不在线；SICL 地址不对；5025 未开 | 检查 IP、网线 / 子网、SICL-LAN 设备名（默认 9,17）；若用裸 socket 需在仪器上开启 Telnet Server。界面不会卡住，日志有具体原因 |
| 没有检测到校准项目 | 未读取；仪器无可用迹线；频率超出模块范围 | 在仪器上为通道显示所需迹线并设置扫描；重新点击“读取仪器设置” |
| 某端口被跳过 | 模块未连接到该端口，或端口未启用；标准件切换异常 | 检查射频连接与端口设置；其余端口 / 通道会继续 |
| 某通道被跳过，提示数据不刷新 | 通道处于 Hold 或未显示迹线 | 在仪器上显示该通道的迹线并让扫描运行；重新校准 |
| 提示扫描超出 LibreCAL 范围 | 频率超出模块系数范围（约 9 kHz–8.5 GHz） | 缩小扫频范围，或换一个范围内的通道 |
| 日志提示通道什么都测不到 | 通道没有任何可用 S 参数 | 检查通道迹线 / 测量参数配置 |
| 校准结果误差大或不一致 | 运行中动过仪器；连接松动；模块未稳定 | 不要在校准过程中操作仪器；检查连接；重新运行 |
| 一个通道只校正了部分参数 | 该通道只测得到这些参数（例如单端口只做 SOLT1） | 要校正更多参数，在仪器上配置对应端口 / 迹线后重新校准 |
| 改了点后系数失效 | 系数与扫描网格绑定 | 重新校准；不要在校准后修改点数 / 频段 |
| 运行时间很长（如 30 Hz、1601 点） | 每条扫描约 51 秒 | 正常；软件已按扫描时间延长链路超时并只扫当前通道。可提高 IFBW 或减少点数 |
| 温度提示未稳定 | 模块正在升温 | 等待，或勾选“温度未稳定也允许校准” |
| 多通道只校了一个 | 仪器只显示一个通道，或读取时有误 | 在仪器上显示需要的通道后重新读取；程序会校准显示通道与当前活动通道 |


## 11  已知限制

- 只支持实际测试过的仪器 / 固件：E5071C（B.12.04，4 端口）与 SNA5026X-E（2 端口）；其他端口配置、型号和固件未验证。
- 隔离项 EX 写 0。
- E5071C 与 SNA 的校准类型 / 系数细节见 docs/e5071c.md、docs/sna.md；本软件不修改扫描设置，扫描需与校准一致。
- SNA 只能按实际应答判断通道可测的 S 参数，且没有校准类型查询。
- 校准后的最差误差是相对 LibreCAL FACTORY 参考的最大差，不是对任意被测件的测量不确定度。
- 校准期间请勿用其他程序或面板同时操作仪器。
- LibreCAL 系数覆盖范围受模块限制（本模块约 9 kHz–8.5 GHz）。


## 12  实测记录（示例）

以下为 E5071C（4 端口）配合 LibreCAL 的实测最差直通误差（校正后与参考之差，显示到 5 位小数；0.00000 表示小于显示精度）：

| 点数 / IFBW | 配置 | 结果（CH1 / CH2 / CH3） |
|---|---|---|
| 201 点 / 70 kHz | CH1 SOLT2，CH2 SOLT2，CH3 SOLT4 | 0.00089 / 0.00089 / 0.00147 |
| 1601 点 / 300 Hz | 同上 | 0.00033 / 0.00050 / 0.00063 |
| 1601 点 / 30 Hz | 同上（总耗时约 78 分钟） | 0.00015 / 0.00012 / 0.00000 |

另一组 201 点 / 300 Hz 的 4 端口验证：48 个系数数组，六对直通最差 0.00063。

---

## Part 2 · English

# LibreCAL-ENA Electronic Calibration Software — User Manual

## Graphical interface · E5071C / Siglent SNA5000X series

*Version 1.0 · December 2026*


## 1  Overview

LibreCAL-ENA calibrates a vector network analyzer (VNA) point by point with a LibreCAL electronic calibration module: the software switches the module through OPEN / SHORT / LOAD / THRU, reads the VNA's raw measurement at every frequency point, solves the VNA error model against the module's FACTORY reference data point by point, and writes the error terms into the VNA, which then applies the correction itself.

This manual covers the graphical version (librecal-gui.exe). A Python command-line version is also included in the repository; see the project README.

Main features:

- Automatic instrument identification (E5071C family / Siglent SNA5000X family);
- Automatic detection of measurement channels, their ports and sweep settings — no manual port selection;
- Independent per-channel calibration: each channel has its own sweep and its own coefficients;
- The calibration type is chosen automatically from the most a channel can measure: full SOLT, single-port, response (thru), or enhanced response (reflection + transmission);
- Optional verification after writing;
- Chinese / English interface follows the system language automatically;
- Reading the instrument runs in a background thread, so a wrong address does not freeze the window;
- The run can be stopped at any time.


### Supported instruments (verified on hardware)

| Instrument | Firmware / configuration | Ports | Status |
|---|---|---|---|
| Agilent / Keysight E5071C | B.12.04, 9 channels / 9 traces | up to 4 | Verified on hardware |
| Siglent SNA5026X-E | V1.0.0.2.15.R2 | 2 | Verified on hardware |

Other models and port options are not verified. Devices such as the AV3629A can be measured but cannot accept a calibration; see the docs directory.


## 2  Environment and files

- Operating system: Windows XP through Windows 11 (built with Qt 5.5.1).
- Delivery: Librecal-ENA-GUI.zip. Extract it and run librecal-gui.exe; the exe needs the Qt DLLs and platforms/qwindows.dll next to it, so extract the whole folder and never copy the exe alone.
- No Python, browser or driver installation is needed (LibreCAL is a USB CDC serial device).
- The interface language follows the system locale: Chinese locale shows Chinese, otherwise English.

Hardware connection:

- The PC connects to the VNA over LAN;
- The LibreCAL module connects to the PC by USB and its RF ports connect to the VNA test ports to calibrate (2- or 4-port module, depending on the module configuration).


## 3  Connecting the VNA

Fill in the "Instrument (VNA)" group at the top of the window:

| Field | Default | Meaning |
|---|---|---|
| IP address | 127.0.0.1 | VNA IP address (local or remote) |
| SICL-LAN | 9,17 | SICL-LAN device name, of the form <server>,<GPIB address>; measured as 9,17 on the E5071C |
| VXI-11 name | inst0 | VXI-11 device name |
| Socket port | 5025 | Raw socket port; the E5071C needs System > Misc Setup > Network Setup > Telnet Server [ON] |

Click "Read instrument settings". The program tries **SICL-LAN → VXI-11 → raw socket** in order and uses the first transport that succeeds. On success the info label shows the model, port count, transport and channel count.

- Reading runs in a background thread. With a wrong address the window stays responsive; after about 3–9 s the info label shows "Connection failed" and the reason is written to the log.
- The last working IP is remembered and tried automatically on the next launch.
- Reading never writes anything to the instrument.


## 4  The window

The window has five groups, top to bottom:

1. **Instrument (VNA)**: IP and transport parameters, the "Read instrument settings" button, and the instrument info. The button is disabled while a read is running.
2. **LibreCAL**: serial port (VID:PID = 1209:4122 devices are listed automatically), coefficient set (FACTORY), Refresh ports, module info and temperature state.
3. **Calibration items (auto-detected: every channel and port, all calibrated on run)**: one row per channel with the channel number, calibration level, ports, points, IFBW and frequency range; the row border colour is the level (section 6). Below it: the LibreCAL temperature hint, two checkboxes and two buttons:
     - "Allow calibration before temperature stabilises": starting is blocked while the module temperature is unstable unless this is ticked;
     - "Verify calibration" (on by default): re-measure after the calibration and report the worst error; turning it off saves about 30% of the time;
     - "Start calibration", "Stop", and the result label.
4. **Measurement steps**: the step table of the run (number, item, connection, status: Pending / Measuring / Done / Failed).
5. **Log**: live record of instrument reads, solved terms, coefficient writes and verification errors.

Ports are fully auto-detected; there is nothing to tick.


## 5  Preparing the instrument

The software uses the instrument's current settings and does not change the sweep. Before calibrating, check every channel you want to calibrate on the VNA:

- **Measurement traces (S-parameters)**: the software infers the ports involved in a channel from its traces (and from the declared calibration type);
- **Frequency range, points, IFBW**: coefficients are tied to the sweep grid; after changing the point count or frequency range you must recalibrate;
- **Frequency range**: must lie inside the LibreCAL module's coefficient range (for this module about 9 kHz–8.5 GHz, using the actual first/last points of the FACTORY data). Outside it the software refuses and says so;
- **Cabling**: every port the calibration needs must be connected to the module; a port that does not respond is skipped and reported in the log;
- Do not change instrument settings or control the instrument from another program during the run.

Instrument-specific notes:

- **E5071C (ENA)**: the channels on screen are given by the window layout (e.g. D12_33 means channels 1, 2, 3); the program calibrates every displayed channel plus the active channel. A channel's ports come from its traces and declared calibration type, and the calibration is a full SOLT over the channel's ports.
- **Siglent SNA5000X**: channels are probed on a separate socket (channels without traces are found too); which parameters a channel can measure is determined by what the instrument actually answers. If a channel measures reflection and transmission (e.g. S11 + S21), enhanced response is used; if it can only measure transmission, response (thru) is used.


## 6  Calibration types and colours

The border colour of a channel row is the calibration type chosen for the run, decided automatically:

| Colour | Level | Calibration type | Meaning and when it applies |
|---|---|---|---|
| Blue | 3 | Enhanced response (ERES) | The channel measures reflection on one port and transmission in one direction (e.g. S11, S21). ED/ES/ER for that port and ET for that direction are written and applied together. Other parameters (e.g. S12, S22) are outside what the channel measures |
| Green | 2 | Full SOLT (SOLTn) | OPEN/SHORT/LOAD on every port of the channel plus through on every port pair; n ports write 3n + 3n(n−1) coefficient arrays (12 for 2 ports, 48 for 4 ports) |
| Yellow | 1 | Single-port SOLT1 | The channel involves reflection on one port only |
| Orange | 0 | Response (thru) calibration | The channel can only measure transmission: ET = measured / reference is written and the instrument normalises by ET (verified) |

Notes:

- Reflection: 3 terms per port (ED/ES/ER); transmission: 3 terms per ordered port pair (EL/ET/EX); this software writes EX = 0 (measured leakage 0.0002–0.005, negligible).
- A channel can apply only one calibration type at a time: on the E5071C, writing ET together with SOLT1 stores ET but the correction engine ignores it (measured). Use enhanced response to correct reflection and transmission together.
- On the E5071C, narrowing the calibration type manually clears the coefficients of the removed ports; widening it again only creates unit values. Do not edit the written calibration type by hand; rerun the calibration to change the ports.


## 7  Procedure

1. Connect the hardware and power up.
2. Set the traces and sweep (points, IFBW, span) on the VNA for every channel to calibrate.
3. Enter the IP in the software, click "Read instrument settings", and check the instrument info and the calibration item list.
4. Confirm the LibreCAL serial port, coefficient set (FACTORY) and temperature. Wait for stability, or tick "Allow calibration before temperature stabilises".
5. Click "Start calibration". When several channels are detected a dialog lists the channels that will be calibrated in turn; confirm to start.
6. The calibration runs automatically: the module switches the standards, the software reads, solves, writes coefficients and (by default) verifies; the step table shows progress. Do not touch the instrument, module or RF connections.
7. When finished the result label shows "Calibration complete" and the log lists each channel's result and worst error; "Stop" cancels at any time.
8. If a port or channel is skipped, the log explains why; fix the cause and rerun.

**Note**: the LibreCAL module switches OPEN/SHORT/LOAD/THRU automatically; you do not swap standards by hand. Just make sure the module's RF ports are correctly and firmly connected to the VNA test ports.


## 8  How the calibration runs (for reference)

1. Read and save the instrument state (sweep, trace parameters and count, trigger mode and scope, active channel, correction switch, ...).
2. To speed up the measurement, on the E5071C the software temporarily keeps one trace and triggers only the target channel (making it the active channel); everything is restored at the end.
3. Measure OPEN/SHORT/LOAD on every port and solve ED/ES/ER point by point.
4. Measure through on every port pair and solve EL/ET/EX (EX = 0).
5. Write the coefficients (:CORR:COEF), save (:CORR:COEF:SAVE), and switch correction on (:CORR:STAT 1).
6. Optional verification: measure the standard/through again and compare with the LibreCAL FACTORY reference, reporting the worst error.
7. Restore the saved instrument state; after a successful run the correction switch stays on.
8. The coefficients live in the VNA and do not depend on this software afterwards.


## 9  Command line

The same exe supports unattended tests. Use --log <file> for output; the LIBRECAL_LOG=<file> environment variable saves the GUI run log.

```
librecal-gui.exe --host <IP> --dump-plan --log plan.txt
    Read the instrument and print the detected calibration plan; nothing is written.

librecal-gui.exe --host <IP> --run-plan --log run.txt
    Read and run the plan directly (no interaction, auto-confirm).

librecal-gui.exe --selftest <IP> 9,17
    Connect to the instrument and LibreCAL and query the key SCPI (model, port count, points, ...).

librecal-gui.exe --selftest <IP> 9,17 --diag
    Print diagnostic query replies (including the channel list).

librecal-gui.exe --selftest <IP> 9,17 --calibrate --ports 1,2 --points 201 --ifbw 300
    Run one calibration directly (self-test).
```

--run-plan uses the instrument's current settings, writes the coefficients and switches correction on; check the instrument state first.


## 10  Troubleshooting

| Symptom | Possible cause | What to do |
|---|---|---|
| "Connection failed" after reading | Wrong IP / network; instrument offline; wrong SICL address; port 5025 closed | Check IP, cable / subnet, SICL-LAN device name (default 9,17); for the raw socket enable Telnet Server on the instrument. The window does not freeze; the log gives the reason |
| No calibration items detected | Not read; no usable traces on the instrument; frequency outside the module range | Show the required traces for the channels on the instrument and set the sweep; click "Read instrument settings" again |
| A port is skipped | Module not connected to that port, or port not enabled; standard switch failed | Check the RF connection and port settings; the other ports / channels continue |
| A channel is skipped, data not updating | Channel on Hold or without a displayed trace | Show a trace for that channel and let it sweep on the instrument; recalibrate |
| Sweep outside the LibreCAL range | Frequency outside the module coefficient range (about 9 kHz–8.5 GHz) | Narrow the sweep or use a channel inside the range |
| Log says the channel measures no usable S-parameter | The channel has no usable S-parameter | Check the channel traces / measurement parameter settings |
| Large or inconsistent calibration error | Instrument touched during the run; loose connection; module not settled | Do not operate the instrument during the run; check connections; rerun |
| A channel corrects only some parameters | The channel only measures those parameters (e.g. a single port gets SOLT1) | Configure the ports / traces on the instrument and recalibrate to correct more |
| Coefficients stop working after changing points | Coefficients are tied to the sweep grid | Recalibrate; do not change points / span after calibrating |
| Very long run (e.g. 30 Hz, 1601 points) | Each sweep takes about 51 s | Normal; the software extends the link timeout to the sweep time and sweeps only the current channel. Raise the IFBW or reduce the points |
| Temperature shown as unstable | Module is warming up | Wait, or tick "Allow calibration before temperature stabilises" |
| Only one channel calibrated | The instrument displays one channel, or the read was wrong | Display the channels you need on the instrument and read again; the program calibrates the displayed channels plus the active channel |


## 11  Known limitations

- Only verified instruments / firmware: E5071C (B.12.04, 4 ports) and SNA5026X-E (2 ports); other port options, models and firmware are untested.
- Isolation EX is written as 0.
- Calibration type / coefficient details for the E5071C and the SNA are in docs/e5071c.md and docs/sna.md; this software never changes the sweep — the sweep must match the calibration.
- On the SNA the measurable parameters are judged from the instrument's actual replies, and there is no calibration-type query.
- The worst error is the maximum difference from the LibreCAL FACTORY reference, not the measurement uncertainty for an arbitrary DUT.
- Do not operate the instrument from the panel or from another program during a run.
- LibreCAL coefficient coverage is limited by the module (about 9 kHz–8.5 GHz for this one).


## 12  Measured results (examples)

Worst through error measured with an E5071C (4 ports) and a LibreCAL module (corrected value versus reference, shown to 5 decimals; 0.00000 means below the display precision):

| Points / IFBW | Configuration | Result (CH1 / CH2 / CH3) |
|---|---|---|
| 201 pts / 70 kHz | CH1 SOLT2, CH2 SOLT2, CH3 SOLT4 | 0.00089 / 0.00089 / 0.00147 |
| 1601 pts / 300 Hz | same | 0.00033 / 0.00050 / 0.00063 |
| 1601 pts / 30 Hz | same (about 78 minutes total) | 0.00015 / 0.00012 / 0.00000 |

Another 4-port verification at 201 points / 300 Hz: 48 coefficient arrays, worst through error across the six pairs 0.00063.

---

LibreCAL-ENA · docs/user-manual-zh-en.md · Word version: docs/Librecal-ENA-User-Manual-zh-en.docx
