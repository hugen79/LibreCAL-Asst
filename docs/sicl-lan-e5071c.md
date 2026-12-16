# SICL-LAN 连接 E5071C 的测试记录

目标：确认能否用 SICL-LAN 方式连接 E5071C，为将来连接老式 E5070B/E5071B 积累经验。

实测对象：Agilent E5071C，固件 B.12.04，面板 SICL-LAN Address = 17。日期：2026-12-09。

## 结论

**SICL-LAN 可用。** 关键是设备名格式：`<SICL-LAN 服务器地址>,<GPIB 仪器地址>`，本机即 `9,17`。

三条路径全部实测可用，且校准精度一致（4 端口、201 点、300 Hz，最差直通误差 0.0006）：

| 方式 | 地址 | 面板要求 |
|---|---|---|
| VXI-11 | `TCPIP0::<ip>::inst0::INSTR` | 无 |
| SICL-LAN | `sicl://<ip>:9,17` | 无（默认已开启） |
| 裸 socket | `socket://<ip>:5025` | `Telnet Server [ON]` |

**SICL-LAN 与 Telnet 完全无关。** 关闭 Telnet Server 后，端口 5024/5025 关闭（扫描只剩 80/111/5900），
但 SICL-LAN 照常工作：实测读到 IDN、201 点、IFBW 300 Hz、完整频率轴与 201 点 S11 数据。
原因是 SICL-LAN 走的是 VXI-11（端口 111），不是 telnet 的 socket。所以如果只想用 SICL-LAN，
不需要开启 Telnet Server。

## 手册怎么说

E5071C 的 LAN 远程控制有两种方式（[LAN远程控制系统](https://documentation.help/E5071C-zh/lan_remote_control_system.htm)）：

| 方式 | 配置要求 |
|---|---|
| SICL-LAN 服务器 | 面板 `System > Misc Setup > Network Setup > SICL-LAN Server [ON]`，设 GPIB 地址，**重启固件生效** |
| Telnet 服务器 | 面板 `Telnet Server [ON]`，端口 23 / 5024（会话）、**5025**（程序） |

## 设备名格式的确定

绕过 VISA，直接用 VXI-11 的 `create_link` 逐个试探。**每个设备名都在独立进程中测试**——同一进程内先开
`inst0` 再开别的名字会复用 link id，产生假阳性（`9` 曾因此"看起来"可用）。

### 第二个数字必须是面板上的 GPIB 地址

固定第一个数字为 9，第二个数字从 0 到 31 全部试过：

| 设备名 | 结果 |
|---|---|
| `9,17` | **WORKS** |
| `9,0` … `9,16`、`9,18` … `9,30` | 建链路成功，写入全部 `io_timeout`（错误码 15） |

只有 17 能传输数据，与面板显示的 SICL-LAN Address 一致。

### 第一个数字是服务器地址，只有 9 和 10 可用

固定第二个数字为 17：

| 设备名 | 结果 |
|---|---|
| `9,17`、`10,17` | **WORKS** |
| `11,17` | 建链路成功，写入错误码 10 |
| `0,17` … `8,17`、`12,17` … `29,17`、`31,17` | `device_not_accessible` |
| `30,17` | `parameter_error` |

### 分隔符必须是逗号

`9:17`、`9;17` 能建链路但写入返回错误码 10；`gpib9,17` 被直接拒绝。

### 不成立的写法

| 写法 | 结果 |
|---|---|
| 裸数字 `9` | 建链路成功，写入错误码 10（非标准码），无法传输 |
| 裸数字 `17`、`0`、`11`、`20`、`30` | `20`/`30` 建链路后返回 `operation_not_supported`；其余被拒 |
| pyvisa `TCPIP0::<ip>::gpib,<n>::INSTR` | `device_not_accessible`（错误码 3） |
| `sicl`、`sicl-lan`、`sicl0`、`lan0`、`inst1`、`inst2` | `device_not_accessible` |

pyvisa 把 `gpib,<n>` 解析成主机+端口，不是设备名，所以必须直接用 VXI-11 协议层。

## 端口映射器

SICL-LAN 不注册固定端口。UDP DUMP 始终只返回程序号 100000（映射器自身，tcp/1999 与 tcp/1996），
**没有 SICL-LAN 服务项**，开启 Telnet 前后都一样。TCP 上的 DUMP 请求超时，映射器不响应。

这说明 SICL-LAN 在这台仪器上就是 VXI-11 经网关设备名访问，不另开端口——这也是为什么扫 5025 找不到它。

## 端到端验证

`9,17` 与 `inst0` 的 8 条查询结果完全一致：

```
*IDN?              -> Agilent Technologies,E5071C,<序列号已隐去>,B.12.04
SENS:SWE:POIN?     -> +201
SENS:BAND:RES?     -> +3.00000000000E+002
SENS:FREQ:STAR?    -> +1.00000000000E+005
SENS:FREQ:STOP?    -> +8.50000000000E+009
SENS1:CORR:STAT?   -> 1
SERV:PORT:COUN?    -> +4
CALC:DATA:XAXIS?   -> +1.00000000000E+005,+4.25995000000E+007,...
```

完整 4 端口校准（201 点 / 300 Hz）：48 项误差项数组、读回零失配、最差直通误差 0.0006，
与 VXI-11 和裸 socket 两条路径一致。

## 实现

`SiclLanTransport`（[scpi.py](../librecal_asst/scpi.py)）直接使用 pyvisa-py 的 VXI-11 协议层，不经过 VISA
资源字符串。驱动按地址前缀选择传输层：

```python
E5071C('TCPIP0::<ip>::inst0::INSTR')   # VXI-11
E5071C('sicl://<ip>:9,17')             # SICL-LAN
E5071C('socket://<ip>:5025')           # 裸 socket
```

## 对 E5070B/E5071B 的意义

[E5070B/E5071B Programmer's Guide](https://www.keysight.com.cn/cn/zh/assets/9018-05243/programming-guides/9018-05243.pdf)
说明其 SICL-LAN 网关地址为 917（仪器固定 9、服务器 17）。本次实测确认了"设备名是两个逗号分隔的数字"
这一格式，因此 E5071B 上很可能用 `17,9` 或类似组合可用。

连接 E5071B 时建议：

1. **先看面板的 SICL-LAN Address**，第二个数字必须与它一致；
2. 第一个数字从 9、10 开始试（本机只有这两个可用）；
3. **每个组合在独立进程中验证**是否真能写入，避免 link id 复用造成假阳性。

若 SICL-LAN 不通，可退回 VXI-11（`inst0`）或裸 socket（5025）。

## 复现方法

```python
from pyvisa_py.protocols import vxi11
client = vxi11.CoreClient('<ip>', 5000)
error, link, _, _ = client.create_link(random.getrandbits(31), 0, 10000, '9,17')
# error=0 后 device_write 应返回 0；若返回 15 或 10，说明该组合不能传输数据
```

判断某个设备名是否可用，**必须检查 `device_write` 的返回值**，只看 `create_link` 会误判。
