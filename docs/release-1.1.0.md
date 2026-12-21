## LibreCAL-Asst v1.1.0 · Windows Qt

下载并解压 **LibreCAL-Asst.zip** 到新目录，运行 `librecal-asst.exe`。读取仪器后，确认标题栏显示 **v1.1.0 · 机型 · EX=0**，避免误用旧版。无需安装 Python。

**恢复面板操作：** 部分仪器在读取设置或校准后仍处于远程模式。待软件操作结束，按仪器屏幕提示，按前面板的 **本地（Local）** 或 **ESC** 键切回本地操作。校准过程中不要切换。

### 更新要点

- **隔离校正**：所有 GUI 机型都不再用电子校准件内部的双负载泄漏校准隔离。SOLT 各端口对的双向 EX 写零并回读，LOAD 仍用于反射校准。旧状态文件不会自动转换，升级后请重新校准。测量高隔离器件前，请用两只独立 50 Ω 负载检查底限。
- **AV3629A 1.2.5**（实验性）：TCP 1024，单 CH1、四条对数幅度迹线。支持原生 SOLT 加 S21/S12 复数 DIV、CST 备份与保存。禁止多通道原生校准。保留两条 DIV；传输 SDATA 不包含 DIV，导出请用 Python `export-hybrid`。
- **AV3656B 1.3.0**（实验性）：TCP 1024，支持单 CH1 初始化、布局恢复和已初始化通道逐通道校准。多通道存在未初始化通道时不自动执行原生初始化。
- 增加直通异常重扫、仪器和频点定位、中文响应处理及校准后面板操作提示。使用前请备份仪器状态，核对 IP、端口和接线。

### 验证范围

AV3629A 双独立负载实测（801 点，300 kHz–8.5 GHz，1 kHz IFBW）：改用 EX=0 后，S21/S12 传输中位数从约 −66 dB 降到 −91/−93 dB。此为特定测试系统结果，不代表仪器保证指标。其他机型的统一零隔离保护经过代码审查和离线测试，未逐台复测最终版本。

## English

Extract **LibreCAL-Asst.zip** to a new folder and run `librecal-asst.exe`. Check the v1.1.0 and EX=0 title after reading the instrument. Back up the instrument before calibration.

**Front-panel control:** Some analyzers stay in remote mode after reading settings or calibrating. Wait for the operation to finish, then follow the instrument's prompt and press **Local** or **ESC** on its front panel. Do not switch modes during calibration.

- All GUI models skip electronic isolation calibration. SOLT writes and checks zero EX for each direction. Recalibrate rather than reusing old states. Check isolation with two independent 50-ohm loads.
- Experimental CETC41 support on TCP 1024: AV3629A 1.2.5 (single CH1 only, SOLT plus reciprocal DIV; use `export-hybrid` for corrected Touchstone data) and AV3656B 1.3.0 (single-channel initialization and guarded multi-channel operation).
- Added through retries, clearer diagnostics, Chinese reply handling and front-panel guidance. See the included model guides for limitations.
