# E5070B/E5071B 命令兼容性比对

把 [librecal_asst/e5071c/instrument.py](../librecal_asst/e5071c/instrument.py) 实际用到的每一条 SCPI 命令，与
Agilent E5070B/E5071B Programmer's Guide（第九版，固件 A.08.10，部件号 E5070-90412）逐条比对的结果。

手册来源：<https://www.keysight.com.cn/cn/zh/assets/9018-05243/programming-guides/9018-05243.pdf>

**结论：校准所需的核心命令全部支持，驱动可以移植。有 3 条命令需要改写，1 条需要重新设计。**

---

## 一、完全支持（无需改动）

### 误差项读写 —— 这是最关键的部分

| 驱动用法 | E5071B 手册 | 一致性 |
|---|---|---|
| `:SENS1:CORR:COEF <term>,<rcv>,<src>,<re>,<im>,...` | `:SENS{1-16}:CORR:COEF` | ✅ 语法、参数顺序、数据格式完全相同 |
| `:SENS1:CORR:COEF? <term>,<rcv>,<src>` | 同上（查询形式） | ✅ |
| `:SENS1:CORR:COEF:SAVE` | `:SENS{1-16}:CORR:COEF:SAVE` | ✅ |
| `:SENS1:CORR:COEF:METH:SOLT4 1,2,3,4` | `:SENS{1-16}:CORR:COEF:METH:SOLT4` | ✅ |
| `:SENS1:CORR:STAT?` / `:SENS1:CORR:STAT <0\|1>` | `:SENS{1-16}:CORR:STAT` | ✅ |
| `:SENS1:CORR:TYPE1?` | `:SENS{1-16}:CORR:TYPE{1-16}?` | ✅ |

手册的误差项名称和约束与 E5071C 一字不差：

> `<numeric>` ES 源匹配 / ER 反射跟踪 / ED 方向性 / EL 负载匹配 / ET 传输跟踪 / EX 隔离
> numeric 1 响应端口，numeric 2 激励端口
> If ES, ER, or ED is used, the response port and the stimulus port must be the same, while EL, ET, or EX
> is used, the response port and the stimulus port must be different.

数据格式也相同：每点一个复数，返回 `NOP×2` 个值，实部在前虚部在后。写入后需执行
`COEF:SAVE` 才生效——与 E5071C 的行为一致。

`COEF:SAVE` 的语义也相同：

> Enabling the calibration coefficients clears all calibration data regardless of whether the data are used
> for the calculation and also clears the calibration type selections.

校准类型 `SOLT1` / `SOLT2` / `SOLT3` / `SOLT4` / `ERES` 全部存在，因此 2、3、4 端口子集校准都能声明。

### 扫描与触发

| 驱动用法 | E5071B 手册 | 一致性 |
|---|---|---|
| `:SENS:FREQ:STAR <Hz>` | `:SENS{1-16}:FREQ:STAR` | ✅ |
| `:SENS:FREQ:STOP <Hz>` | `:SENS{1-16}:FREQ:STOP` | ✅ |
| `:SENS:SWE:POIN <n>` | `:SENS{1-16}:SWE:POIN` | ✅ |
| `:SENS:BAND:RES <Hz>` | `:SENS{1-16}:BAND:RES` | ✅ |
| `:SENS:SWE:TIME?` | `:SENS{1-16}:SWE:TIME?` | ✅ |
| `:TRIG:SOUR MAN` / `INT` | `:TRIG:SOUR` | ✅ |
| `TRIG:SING` | `:TRIG:SING` | ✅ |
| `:INIT:CONT 1` | `:INIT:CONT` | ✅ |
| `*OPC?`、`*IDN?` | 通用命令 | ✅ |
| `:CALC:PAR<n>:DEF <Spar>` | `:CALC{1-16}:PAR{1-16}:DEF` | ✅ |
| `:DISP:WIND1:TRAC<n>:Y:RPOS1 1` | `:DISP:WIND{1-16}:TRAC{1-16}:Y:RPOS` | ✅ |

`CALC:PAR<n>:DEF` 尤其重要——它是"读取任意 S 参数"的前提，手册示例里正是这么用的：

```
780 OUTPUT @Agte507x;":CALC1:PAR"&VAL$(I)&":DEF "&Para1$(I)
790 OUTPUT @Agte507x;":CALC1:PAR"&VAL$(I)&":SEL"
```

---

## 二、需要改写（3 条）

### 1. 读取迹线数据

驱动用 `:SENS:DATA:CORR? <Spar>`（E5071C 特有），E5071B 手册**没有**这个命令。E5071B 用的是：

```
:CALC{1-16}:DATA:SDAT?      修正后的复数数据（每点两个值）
:CALC{1-16}:DATA:FDAT?      格式化数据（每点一个值）
:CALC{1-16}:DATA:SMEM?      存储的修正后复数数据
:CALC{1-16}:DATA:FMEM?      存储的格式化数据
```

关键差异：E5071B 这组命令作用于**当前选中的迹线**（由 `:CALC{1-16}:PAR{1-16}:SEL` 指定），不带 S 参数参数。
所以驱动里"先 `PAR1:DEF` 再读"的写法要改成"先 `PAR<n>:SEL` 再读"，这与 E5071C 上
`SENS:DATA:CORR?` 忽略参数的行为异曲同工。

`read_raw()` 用的 `:SENS:DATA:RAWD?` 同样没有对应命令。E5071B 上取原始数据需要**关闭修正后读
`CALC:DATA:SDAT?`**——这正是 `calibration.py` 里 `prepare_for_raw()` 的做法，所以逻辑上是通的。

### 2. 读取频率轴

驱动用 `:CALC:DATA:XAXIS?`，E5071B 手册没有。E5071B 用的是：

```
:SENS{1-16}:FREQ:DATA?      读出全部测量点的频率
```

手册把它归类为"激励数据数组"（stimulus data array），每个通道一个，只读。

这条对移植是好消息：AV3629A 上因为没有频率轴查询而不得不自己算线性栅格，
**E5071B 有正式命令可读**，可以直接替换 `axis()` 的实现。

### 3. 迹线位置参数

驱动写 `:DISP:WIND1:TRAC{i}:Y:RPOS1 1`，E5071B 的写法是 `:DISP:WIND{w}:TRAC{t}:Y[:SCALe]:RPOSition`。
这条只影响屏幕显示，不影响测量，改动成本很低。

---

## 三、需要重新设计（1 条）

### `setup_traces()` 的迹线数量

驱动一次启用 9 条迹线（4 端口校准需要）。E5071B 支持 16 通道、每通道 16 个参数，
手册示例里用 `:CALC{1-16}:PAR:COUN` 设置迹线数，因此 9 条不是问题。

但需注意端口数取决于选件。E5071B 与 E5071C **两者都有 2 端口和 4 端口机型**：

- E5071B：手册中 `4-port` 出现 72 次、`2-port` 94 次
- E5071C：选件 230/235/240/245/260/265/280/285 为 2 端口，430/435/440/445/460/465/480/485 为 4 端口
  （[E5071C 选件表](https://www.alldatasheet.jp/html-pdf/858437/KEYSIGHT/E5071C/1161/3/E5071C.html)）

**2 端口机型上不存在 S31/S41 等参数**，`setup_traces()` 必须按实际端口数裁剪，否则会在
`CALC:PAR:DEF` 上报错。

这一点对两个型号**同样成立**，不是 E5071B 独有的移植问题。现有驱动曾假定 4 端口，在 E5071C 的
2 端口机型上也会失败——只是此前只在 4 端口机上验证过，所以没有暴露出来。

现已改为向仪器查询端口数，不再假定：

| 命令 | 实测结果（E5071C，4 端口机） |
|---|---|
| `SERV:PORT:COUN?` | `+4` |
| `*OPT?` | `480,1E5` — 首项 480 即 4 端口选件 |

`port_count()` 优先用 `SERV:PORT:COUN?`，失败时回退到解析 `*OPT?` 的首位数字（2xx 为 2 端口，
4xx 为 4 端口）。E5070B/E5071B 手册未列出 `SERV:PORT:COUN?`，移植时靠 `*OPT?` 这一路。
实测 `setup_traces()` 在 4 端口机上自动启用 9 条迹线，完整校准结果不变（最差直通误差 0.0006，
读回零失配）。

---

## 四、移植建议

改动集中在 `instrument.py` 的三个方法，其余代码（求解器、校准流程、CLI）不用动：

| 方法 | 改动 |
|---|---|
| `read_param()` | 改用 `CALC<n>:PAR<n>:SEL` + `CALC<n>:DATA:SDAT?` |
| `read_raw()` | 同上（修正关闭状态下读 `SDAT?`） |
| `axis()` | 改用 `:SENS<n>:FREQ:DATA?`，比现在的实现更可靠 |
| `setup_traces()` | 已按端口数自动裁剪，无需再改（`SERV:PORT:COUN?` 不可用时回退到 `*OPT?`） |

建议实现方式：在驱动里加一个 `family` 属性区分命令拼写，或直接为 E5071B 写一个
`librecal_asst/e5071b/instrument.py`，复用同一套接口（`calibration.py` 只依赖
`identify/set_sweep/sweep_time/axis/setup_traces/prepare_for_raw/read_param/apply_terms/hand_back`
这九个方法）。

## 五、待实机验证

以上全部基于手册文本比对，**尚未在 E5070B/E5071B 实机上运行**。手册明确说明它适用于固件
A.08.10，不同固件版本可能有差异。实机验证时优先确认三点：

1. `COEF:SAVE` 是否真能接受外部写入的误差项（这是整个方法的前提）；
2. `CALC:DATA:SDAT?` 是否确实忽略参数、只返回选中迹线；
3. `FREQ:DATA?` 返回的栅格是否与写入误差项时的扫描设置一致。
