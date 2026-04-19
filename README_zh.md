# VibeKeyboard

[English](README.md) | 简体中文

> **用 Claude Code 构建的 Claude Code Keyboard！**

ESP32-S2F 8 键机械键盘固件，带 ILI9488 3.5 寸屏幕、WS2816B RGB 背光灯、拨轮开关和 USB CDC 串口通信。

完整的项目构建笔记见：[知乎专栏文章](https://zhuanlan.zhihu.com/p/2015244868490900434)。

## 效果图

| | |
| --- | --- |
| ![开机欢迎页](assets/figure1.jpeg) | ![AskUserQuestion 选项](assets/figure2.jpeg) |
| ![多问题 Ask](assets/figure3.jpeg) | ![Permission 请求](assets/figure4.jpeg) |

## 项目缘起

这个项目最初是一份礼物。我和几个朋友都是 Claude Code 的忠实粉丝，当时想给他们做点特别的小东西——一个让 Claude Code vibe-coding 过程更有趣的实体伙伴。所以项目里专门保留了一套"礼物构建"流程（参见下方的 [礼物构建](#礼物构建) 章节），可以把固件定制给特定的朋友。

## 欢迎参与

非常欢迎贡献代码！如果你也喜欢 Claude Code 并且愿意折腾硬件，欢迎一起来把 Claude Code 的硬件周边生态建起来——无论是新功能、Bug 修复、外设驱动、UI 创意，还是全新的硬件形态都欢迎。较大的改动建议先开个 Issue 讨论，小改动可以直接提 Pull Request。

## 配套 Bridge

本项目依赖 [cc-remote-control-server](https://github.com/ly0/cc-remote-control-server) 项目在 Claude Code 和硬件设备之间进行通信。如果你希望使用其他集成方式，也可以通过自定义 `bridge_server.py` 来实现自己的主机交互逻辑。

## 硬件

- **主控:** ESP32-S2F
- **屏幕:** ILI9488 320x480 (横屏)，i8080 8-bit 并行接口
- **按键:** 8 个机械键 + 3 路拨轮开关（左/右/按下）
- **背光:** 8 颗 WS2816B RGB LED，菊花链连接
- **通信:** USB CDC 串口

详细引脚定义见 [hardware.md](hardware.md)。

## 编译

### 1. 安装 ESP-IDF v5.4

```bash
mkdir -p ~/esp && cd ~/esp
git clone -b v5.4.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s2
```

### 2. 激活 ESP-IDF 环境

每次打开新终端都需要执行：

```bash
source ~/esp/esp-idf/export.sh
```

### 3. 设置目标芯片

首次编译前执行一次：

```bash
cd /path/to/vibekeyboard
idf.py set-target esp32s2
```

### 4. 编译

```bash
idf.py build
```

托管组件（ILI9488 驱动、LVGL、TinyUSB、LED Strip）会在首次编译时自动下载到 `managed_components/` 目录。

### 5. 烧录

烧录完整镜像（bootloader + 分区表 + app）：

```bash
idf.py flash
```

或指定串口：

```bash
idf.py -p /dev/ttyUSB0 flash
```

如果设备上已经有 bootloader 和分区表，只是在迭代固件代码，可以只烧录 app 分区，这样会跳过 bootloader 和分区表，也不会影响其他分区（比如字库），速度快很多：

```bash
idf.py app-flash
```

### 6. 查看日志

```bash
idf.py monitor
```

烧录并同时查看日志：

```bash
idf.py flash monitor
```

## 礼物构建

如需构建带礼物层的定制固件（自定义欢迎画面 / 收礼人名），在默认 sdkconfig 基础上叠加 `sdkconfig.gift`：

```bash
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.gift" build
```

`sdkconfig.gift` 会开启 `CONFIG_GIFT_MODE`，并通过 `CONFIG_GIFT_RECIPIENT` 设置收礼人名字。构建前可以先编辑 `sdkconfig.gift` 修改消息内容。构建完成后，用 `idf.py flash` 或 `idf.py app-flash` 正常烧录即可。

## USB 串口协议

设备通过 USB CDC 串口上报按键事件，格式为 JSON：

**按键事件：**
```json
{"type":"key","id":0,"state":"press"}
{"type":"key","id":0,"state":"release"}
```

**拨轮事件：**
```json
{"type":"rotary","dir":"left"}
{"type":"rotary","dir":"right"}
{"type":"rotary","dir":"click"}
```

**LED 控制命令（PC -> 设备）：**
```json
{"cmd":"led","id":0,"r":255,"g":0,"b":0}
```

## 项目结构

```
vibekeyboard/
├── CMakeLists.txt
├── sdkconfig.defaults
├── main/
│   ├── CMakeLists.txt
│   ├── idf_component.yml    # 托管组件依赖
│   ├── main.c               # 入口
│   ├── display.c/h          # ILI9488 + LVGL
│   ├── keys.c/h             # 按键扫描
│   ├── leds.c/h             # WS2816B LED
│   └── usb_serial.c/h       # USB CDC 串口
└── managed_components/       # 自动下载，不需要提交
```
