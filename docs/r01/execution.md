# DESKBOT-R01 执行记录

[Notion 任务](https://app.notion.com/p/43e98a4c29e681459978d8d6c5b111f2) · [DeskBot 项目](https://app.notion.com/p/43798a4c29e6811baa3de3f008b90a6b) · [实物验收](acceptance.md)

## 基线与可恢复备份

- 分支为 `deskbot/r01`。上游为 `summer-exe/deskbot@40731169c5f9005d765ac56c89962e29122c670e`，保留 Apache 2.0 和 NOTICE。微雪 Arduino libraries 来自 `waveshareteam/ESP32-S3-Touch-AMOLED-1.75@54816190c194c3a9cf612f85063899c89b18a776`。
- 使用 Arduino CLI 1.5.1、Arduino-ESP32 3.3.10 和 esptool 5.2.0（备份）/ 5.3.0（Core 烧录工具）。工具链缓存移至 F 盘项目的忽略目录 `build/r01-tools`，C 盘安装因空间不足终止。
- 通过 Windows USB VID/PID 303A:1001 和 esptool 确认唯一目标为 COM3 上的 ESP32-S3，芯片修订 v0.2，8 MiB PSRAM、16 MiB Flash。刷写前逐次读回两份 16,777,216 字节镜像，SHA-256 均为 `ed11e9e668ca0ab92c7aa6e1dab5dd913bae3387ee8f1aa0712c9a74ca2ec90f`。将 USB 全片连续读取改为小块读回，规避 Windows 串口丢包。
- 原厂镜像、复读镜像与清单均保存在仓库外。两份镜像留存在清单相邻目录。恢复入口有目标芯片及镜像校验，本轮保留原厂备份。

```powershell
$factory = "$env:LOCALAPPDATA\DeskBot-R01\factory\20261222-115918-190\manifest.json"
```

## 开发覆盖

| 里程碑 | 实现 |
| --- | --- |
| M2.2 | Windows 环境、双份原厂备份、构建、烧录、监视、恢复与烟测入口。 |
| M2.3 | 复用上游的眼睛渲染和倾斜映射，增加触摸反馈、屏上测试菜单和 3 秒节流诊断。 |
| M2.4 | 复用板载 ES7210 / ES8311 及 Grok Voice WebSocket 音频路径，中文模式，支持 RAM 配置、麦克风电平、双音、主动联网、错误提示和限次重连。 |
| M3.1 | Wire1 的 GPIO18/16 与 PCA9685 默认地址 0x40，默认锁定，两轴单独限幅、限速、回中、停止和释放。 |
| M3.2 | 离线演示按聆听、思考、语音表情、双轴顺序动作、返回待机运行。在线收到模型工具请求时，仍需本地启用、语音轮次有效及角度合法。 |

## 验证记录

- PowerShell 语法和 Python 字节码编译通过。缺少备份清单的烧录与缺少显式确认的恢复均在写入前拒绝。
- 原版 `face_loop` 和 `deskbot_r01` 同参数编译通过。整合版占程序分区 1,260,655 字节（40%）。[构建日志](logs/build.txt)
- 烧录 COM3 后，esptool 校验 bootloader、分区表、boot_app0 和应用程序共四段均通过。[烧录日志](logs/flash.txt)
- 两次完整读取 SHA-256 相同，刷写前已再次核对仓库外的两份文件。恢复入口做过阻止误写的测试，保留实板上的 R01。[备份记录](logs/factory.txt)
- 实板烟测 PASS。无凭据启动且 Wi-Fi 关闭，屏幕驱动、CST9217、QMI8658、ES8311/ES7210 初始化正常。待机约 50 FPS，麦克风 RX 计数增长，提示音经 I²S 发送 19 个音频块。USB 软件重启后回到离线待机。[串口日志](logs/board-smoke.txt)
- 实板软件自测通过，覆盖 RAM 配置与清除、无凭据拒绝上线、模拟断网、触摸事件入口、舵机越界拒绝、PCA9685 缺失预览、两轴离线演示和取消。PCA9685 探测为缺失，扬声器是否插接无法由 I²S 计数判断。未启动计费会话，实际中文问答与联网中断待实测。
- 实物验收覆盖屏幕、触摸与姿态、扬声器听感、真实中文对话、联网断开与恢复，以及独立供电下的两轴动作。见 [实物测试指南](acceptance.md)。
- 工程使用本地 Git。上游远端只用于获取参考源码，交付待同步到用户仓库。

## 固件文件

| 文件 | SHA-256 |
| --- | --- |
| `build/r01/deskbot_r01/deskbot_r01.ino.bin` | `c862a724ddaf6eb41d62185344a8179fcd7b632bc690bef1bae7490510a41a24` |
| `build/r01/deskbot_r01/deskbot_r01.ino.merged.bin` | `f2d9e98870c456d0771ff697ecee131e4f94fb371e56e094477ee707d27d1e30` |
