# DeskBot R01 实物验收

适用板卡为微雪 ESP32-S3-Touch-AMOLED-1.75 Rev1.1 标准裸板（31261，无 GPS）。整个验收使用同一份整合固件。主板用 USB 供电。锂电池、TPS61088 和装壳留到 M4。

## 扬声器与舵机接线

接线前拔掉主板 USB，并关掉舵机电源。将屏幕朝下、元件面朝上，找到标有 `SPK` 的两针座与板缘 H2 扩展焊盘。按 **丝印信号名** 找 `IO18`、`IO16`、`3V3` 和 `GND`。图分别标注信号与供电线路，连接器方向以实物丝印为准。板卡型号及 H2、SPK 位置参见 [Waveshare 板卡资料](https://docs.waveshare.com/ESP32-S3-Touch-AMOLED-1.75) 和 [Rev1.1 原理图与板图](https://files.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.75/ESP32-S3-Touch-AMOLED-1.75.pdf)。

```text
Windows USB ───────────────► Waveshare 主板
                              SPK 两针座 ───────────► 已确认匹配的扬声器
                              IO18 ─────────────────► PCA9685 SDA
                              IO16 ─────────────────► PCA9685 SCL
                              3V3 ──────────────────► PCA9685 VCC
                              GND ─────────┬────────► PCA9685 GND
独立稳压 5 V 电源  - ────────────────────────┘           │
                   + ───────────────────────────────► PCA9685 V+
                                                       CH0 S/V+/GND ──► 舵机 0
                                                       CH1 S/V+/GND ──► 舵机 1
```

| 起点 | 终点 | 核对项 |
| --- | --- | --- |
| 主板 `SPK` | 扬声器配套插头 | 确认 MX1.25 两针插头、规格和接线。两根扬声器线都接 SPK，使用板载功放的两端输出。 |
| `IO18`、`IO16` | `SDA`、`SCL` | 固件使用 `Wire1` 100 kHz，板载 I²C 保留在 GPIO15/14。PCA9685 A0–A5 保持默认，地址 `0x40`。 |
| `3V3` | 驱动板逻辑 `VCC` | 3.3 V 逻辑与 I²C 上拉。核对手上的模块将 `VCC` 和 `V+` 分为独立电源轨。 |
| 主板 `GND`、电源负端 | 驱动板 `GND` | 三方共地。检查 5 V 电源的正负极与空载输出。 |
| 独立稳压电源 +5 V | 驱动板 `V+` | 仅接驱动板的舵机电源输入。使用带限流、能承受两只舵机瞬态电流的电源。主板 VBUS 和 3V3 不接 V+。 |
| `CH0`、`CH1` | 两只 MG90S | 对照每路 S / V+ / GND 丝印插接。常见黄或橙为 S、红为 V+、棕或黑为 GND，线序以舵机标签为准。 |

如果板上已有电容插座，可在断电时将 1000 µF 电容并到 V+ 和 GND，正脚接 V+、条纹负脚接 GND。先让两只舵机空载并留足摆动空间。PCA9685 存在时，固件启动只发全关输出指令。软件 `STOP` 请求关闭 PWM 并撤销启用。I²C、主板或独立电源异常时，直接切断舵机 5 V。电源、线序与 PWM 寄存器参见 [PCA9685 接线](https://learn.adafruit.com/16-channel-pwm-servo-driver/hooking-it-up) 和 [NXP 数据手册](https://www.nxp.com/docs/en/data-sheet/PCA9685.pdf)。

## 按顺序验收

| 顺序 | 操作 | 通过标准 |
| --- | --- | --- |
| 1 · USB | 只接主板 USB。等待动态眼睛，拔下 USB，再插回一次。 | 两次启动都直接显示动态眼睛，连续运行无重启。 |
| 2 · 表情 | 轻触眼睛，向左和向右倾斜后放平。点屏幕底部 `Tests` 进入，点 `Back` 返回。 | 点触看到短暂笑眼，视线随倾斜变化并恢复。菜单和返回都能点中。 |
| 3 · 音频与中文问答 | 断开 USB 接扬声器，再上电。进 `Tests → Speaker Tone` 听两音，进 `Mic Level` 在 5 秒内说话、停顿各一次。按下节加载配置，再点 `Tests → Grok Voice → Start Online`。看到 `MIC LIVE` 后问「请用普通话说说你是谁」。关闭 Wi-Fi 后确认恢复，必要时按 `STOP` 结束。 | 听到两音，麦克风读数随说话变化，联网时听到中文回答，看到聆听、思考和说话状态。断网给出错误提示，停止舵机并重试，取消或重试用尽后回到可用的离线界面。 |
| 4 · 单轴 | 按上图断电接线。给主板接 USB，给舵机接独立 5 V。先看一会儿确认无上电自转。点 `Tests → Arm Servos → Confirm Safe`，再点 `CH0 Wiggle`，结束后点 `CH1 Wiggle`。再试一次并在动作中点 `STOP`。 | 一次只动一轴，小幅摆动、回中、释放，主板无重启。停止后再次试动须重新启用。 |
| 5 · 联动 | 确认两轴可动、扬声器可用后重新启用舵机，运行 `Tests → Offline Demo`。再启动 `Grok Voice`，等 `MIC LIVE` 后说「请小幅摆动 0 号舵机」。 | 离线按聆听、思考、两次声响和两轴逐次动作回到待机。在线只响应明确指令，CH0 能小幅摆动并返回。取消或掉线应撤销启用。 |

舵机启用 120 秒后自动释放并上锁。软件速度限制作用于相邻 PWM 目标，初次下发中位时轴会从实际当前位置回中。每路初值 1500 µs，允许 1380–1620 µs，默认摆动 ±8° 指令量。实物角度随舵机校准而变。串口可用 `center 0`、`center 1`、`angle 0 5`、`release` 和 `stop`。关闭输出后可用 `cal 0 1500 1390 1600` 独立微调 CH0，CH1 用 `cal 1 …`，重启恢复默认。

## 配置语音与串口查看

在项目目录打开 PowerShell。先关掉占用串口的监视器，再运行：

```powershell
.\scripts\deskbot.ps1 -Action Configure -Port COM3
```

按提示输入 Wi-Fi SSID、密码和 Grok API key。密码和 key 采用隐藏输入，参数字段见 [空模板](../../firmware/deskbot_r01/config.example.json)。凭据存于主板 RAM，重启或发送 `config clear` 后清除。固件只在手动选择 `Start Online` 或发送 `online start` 后连网并采集要上传的音频，看到 `STOP / MIC LIVE` 时可说话。一轮回答播完后，约 8 秒内可继续提问。超时恢复离线，主动会话总时长约 90 秒。Wi-Fi 或连接中断最多再试两次，失败时需根据提示重新开始。接口可能计费。参见 [Grok Voice 官方文档](https://docs.grok.com/developers/model-capabilities/audio/speech-to-speech)。

```powershell
.\scripts\deskbot.ps1 -Action Monitor -Port COM3
```

键入 `help` 查看命令，`status` 查看 FPS、IMU、音频和舵机，`Ctrl+C` 退出。有疑问时在验收表对应行记录未达到的结果和串口提示。 `R01 smoke: PASS` 指 USB、离线软件流程、板载器件初始化和 I²S 数据计数通过，目视、听感和舵机实际角度由上表验收。

## Windows 构建、重烧与恢复

```powershell
.\scripts\deskbot.ps1 -Action Setup
.\scripts\deskbot.ps1 -Action Build
.\scripts\deskbot.ps1 -Action Identify -Port COM3
```

构建输出在 `build/r01`。重烧使用本轮交付记录中的原厂备份清单。若 Windows 更换 COM 编号，删掉 `-Port COM3` 可自动选择唯一的 Espressif USB Serial/JTAG 端口。`Backup` 用于刷 R01 **之前**生成原厂清单，脚本会为每次备份建立独立目录。

```powershell
$factory = "$env:LOCALAPPDATA\DeskBot-R01\factory\20261222-115918-190\manifest.json"
.\scripts\deskbot.ps1 -Action Flash -Port COM3 -Manifest $factory
.\scripts\deskbot.ps1 -Action Smoke -Port COM3
```

确认要回到原厂固件时，关掉监视器，断开舵机独立电源，并执行：

```powershell
.\scripts\deskbot.ps1 -Action Restore -Port COM3 -Manifest $factory -ConfirmRestore
```

恢复操作核对原始镜像长度、两次读回的 SHA-256 及目标 MAC，从 `0x0` 写入完整原始 Flash，再读回验证。原则上保持本轮原厂备份目录完整。
