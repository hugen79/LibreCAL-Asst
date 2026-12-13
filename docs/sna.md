# Siglent SNA5000X 系列支持

已在 **SNA5026X-E**（固件 V1.0.0.2.15.R2，2 端口）上实测通过，Python 驱动与 Qt GUI 均可完成
逐点校准并把系数写入仪器。

## 连接

仪器默认提供 SCPI 原始套接字 **TCP 5025**，同时 VXI-11（端口映射器 UDP/111）也可用。
GUI 的自动探测顺序是 SICL-LAN → VXI-11 → socket，在这台机器上最终走 VXI-11。

```
python -m librecal_ena.sna.cli info --resource socket://192.168.8.133
```

## 与 E5071C 的差异

| 项目 | E5071C | SNA5000X | 影响 |
|---|---|---|---|
| `:SENS:DATA:CORR? <Spar>` | **忽略参数**，返回当前选中迹线 | **尊重参数** | SNA 不需要改迹线，校准不干扰用户显示 |
| `:SENS:CORR:TYPE<n>?` | 支持，返回 `SOLT2,+1,+2,...` | **不支持**（-113） | 无法查询校准类型，改为回读系数确认 |
| 校准类型声明 | `:CORR:COEF:METH:SOLT2 1,2` | 同（`METHod` 全拼也可） | 无需特殊处理 |
| 系数写入 / 回读 / SAVE | `:CORR:COEF <term>,<r>,<s>,...` / `:CORR:COEF?` / `:CORR:COEF:SAVE` | 同 | 无需特殊处理 |
| 端口数 | `SERV:PORT:COUN?`（或 `*OPT?`） | `SERV:PORT:COUN?` | 直接读取 |
| IFBW | `:SENS:BAND:RES` | `:SENS:BAND` / `:SENS:BAND:RES` | 同一写法的短格式即可 |
| 迹线 | 读取前必须 `:CALC:PAR1:DEF` | 不需要 | — |

`setup_traces()` 在 SNA 上是**空操作**：实测即使屏幕上只有一条 S22 迹线，`SENS:DATA:CORR?`
仍能读回 S11/S21/S12/S22 四条曲线。

## 实测结果

201 点、IFBW 10 kHz、频率 100 kHz–8.5 GHz：

| 项目 | 结果 |
|---|---|
| 1 端口校准 | 3 项数组，回读不匹配 0，标准件复现 3.5e-16 |
| 2 端口校准 | 12 项数组，回读不匹配 0，最差直通误差 **0.0024**（GUI 45 s，Python 36 s） |
| 校正效果 | SHORT 校正读数 −0.7158，FACTORY 真值 −0.7154 |

校正前后对比（端口 1，同一标准件）：

| 标准件 | 校正后 | 原始 | FACTORY 真值 |
|---|---|---|---|
| OPEN | +0.9952 | +0.9956 | 0.9924 |
| SHORT | **−0.7158** | −0.7133 | −0.7154 |
| LOAD | +0.0675 | +0.0688 | 0.0679 |

SNA 本身的原始精度已经不错，校准把读数进一步拉向真值。

## 系数导入的可行做法

按编程手册（SNA5000A Programming Guide，3.4.7 节）的顺序：

```
:SENS1:CORR:CLEAR
:SENS1:CORR:COEF:METHOD:SOLT2 1,2           声明校准类型
:SENS1:CORR:COEF ED,1,1,<2*NOP 个值>         每个误差项一个数组
...
:SENS1:CORR:COEF:SAVE                        激活
:SENS1:CORR:COEF? ED,1,1                     回读确认
```

要点：

* 查询形式只需要两个端口号 `{ES|ER|ED|EL|ET|EX},<rcv>,<src>`。
* **没有校准数据时查询会报 -200 并超时无应答**，看起来像"命令不支持"；必须先写入再读。
* 命令头支持缩写（`SENS`/`CORR`/`COEF`/`METH` 均可），全拼与缩写都能用。
* 扫描点数与数组长度绑定，改点数会让系数失效。

## 频率范围不能超出 LibreCAL 的系数数据

LibreCAL 的 FACTORY 系数覆盖 **9 kHz – 8.5 GHz**（1202 点，缓存与实时读取一致）。超出这个范围的扫描
没有参考数据，只能靠外推，那已经不是校准了，软件因此拒绝：

```
ERROR: the sweep 0.100-26.500 GHz is outside the LibreCAL coefficient range 0.000-8.500 GHz;
narrow the sweep or choose a channel that stays inside it
```

实测两个通道：

| 通道 | 范围 | 结果 |
|---|---|---|
| CH1 | 0.1 MHz – 8.5 GHz | 允许（正好在范围内）|
| CH2 | 0.1 MHz – 26.5 GHz | 拒绝（超出参考数据）|

所以 **26.5 GHz 无法用 LibreCAL 校准**，这是模块本身的限制，不是软件的问题。仪器支持到 26.5 GHz，
但电子校准件的参考数据只到 8.5 GHz；该频段只能用传统机械校准件。

## 多通道：只校准激活通道

SNA 支持多个测量通道（手册里 `:SENSe{[1]-256}`，上限 256），**每个通道可以有各自独立的频率扫描**。
系数数组绑定到某一个扫描，所以一次校准只能对应一个通道。

软件的做法是**只校准当前激活的通道**，并在开始前让操作者确认：

```
该仪器有 2 个测量通道，软件只能校准当前激活的通道 2（201 点，IFBW 10000 Hz）。

请确认仪器正显示你要校准的通道，再继续。若不对，请先在仪器上切换通道。
```

日志同时记录：

```
the SNA has 2 measurement channels (1,2); only the active channel 2 is calibrated
SNA channel 2: 201 points, 0.000-6.000 GHz
```

通道数是推导出来的，因为手册里没有"当前通道数"查询（`:SERVice:CHANnel:COUNt?` 返回的是**上限**
256）：取 `:CALC:PAR:CAT?` 里出现的不同 `CHn` 前缀，再并上 `:SERVice:CHANnel:ACTive?` 报告的
当前通道（防止某个通道刚建好还没有迹线）。

### 通道必须显式寻址

实测这台仪器上两种写法作用域不同：

| 命令 | 作用对象 |
|---|---|
| `:SENS:`（不带通道号） | **固定是 CH1**，与活动通道无关 |
| `:CALC:DATA:XAXIS?` | **跟随活动通道** |
| `:SENS<ch>:…` / `:SENS<ch>:FREQ:DATA?` | 指定通道 |

所以混用会把一个通道的点数配到另一个通道的频率轴上，得到一个看似正常、实际错误的校准。
驱动和 GUI 现在一律使用 `:SENS<ch>:…`，坐标轴也用 `:SENS<ch>:FREQ:DATA?`
（`:CALC:DATA:XAXIS?` 只是碰巧指向活动通道，操作者中途切换通道就会出错）。

### 通道必须测量所需的 S 参数

2 端口校准需要 S11/S21/S12/S22。如果活动通道没有测量某个参数，仪器对该查询回答单个
`9.91e37`（无效哨兵值）而不是数组，软件会明确中止：

```
ERROR: P2 OPEN: got 0 points instead of 201 — the active channel does not measure S22.
Add that measurement on the instrument (or choose a channel that has it) and try again.
```

实测 CH2（0.1M–6 GHz）当前只测 S11，所以只能做 1 端口校准；要在该通道做 2 端口，
需先在仪器上为它加上 S22/S21/S12 的测量。

## 读数必须用单次扫描模式

在**连续扫描**模式下 `TRIG:SING` + `*OPC?` 并**不**等待新的扫描完成，读回的是上一个标准件的
数据（实测 CH2 上 9 次有 8 次是旧的，表现为"读数滞后一个标准件"）。切到单次扫描
（`:INIT:CONT 0`）后同样的时序 9/9 正确，只需 40 ms 余量。

驱动和 GUI 在测量期间都用 `:INIT:CONT 0`，结束后恢复原值。

## 只连接了一个端口时

如果仪器上只有一个端口可用（或 LibreCAL 只接到一个端口），却选择校准两个端口，第二个端口会失败。
这台 SNA 没有可查询的"端口启用"状态（手册里只有硬件端口数 `:SERVice:PORT:COUNt?`），
所以软件是在测量时判断的：

**三个标准件的读数完全相同，就说明模块没有在切换该端口。** 实测 port 2 未连接时，
OPEN / SHORT / LOAD 都读到 1.0103，而正常时应分别是 1.01 / −0.71 / 0.07。

软件会因此立即中止（不再盲目重试），并给出：

```
ERROR: port 2: OPEN, SHORT and LOAD all read 1.0103 — the LibreCAL is not switching this port.
Check that the module is connected to it and that the port is enabled on the instrument,
then recalibrate with only the ports that are actually connected.
```

中止发生在写入系数之前，仪器原有校准不受影响（实测失败后 `CORR:STAT`、触发源、连续扫描均恢复原值）。

正确做法是只勾选实际接好的端口。界面默认会根据仪器当前测量的 S 参数推导端口，通常已经是对的；
手动多选时会在端口栏右侧给出警告。

## 已知现象

校准结束后 `:SYST:ERR?` 偶尔留有一条 `-200,"Execution error"`。逐项排查未发现对应命令
（系数写入、SAVE、回读、触发、状态恢复均正常，校正效果也已验证），不影响校准结果。
