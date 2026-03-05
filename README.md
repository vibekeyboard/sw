# VibeKeyboard

ESP32-S2F 8键机械键盘固件，带 ILI9488 3.5寸屏幕、WS2816B RGB背光灯、拨轮开关和 USB CDC 串口通信。

## 硬件

- **主控:** ESP32-S2F
- **屏幕:** ILI9488 320x480 (横屏)，i8080 8-bit 并行接口
- **按键:** 8个机械键 + 3路拨轮开关（左/右/按下）
- **背光:** 8颗 WS2816B RGB LED，菊花链连接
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

托管组件（ILI9488驱动、LVGL、TinyUSB、LED Strip）会在首次编译时自动下载到 `managed_components/` 目录。

### 5. 烧录

```bash
idf.py flash
```

或指定串口：

```bash
idf.py -p /dev/ttyUSB0 flash
```

### 6. 查看日志

```bash
idf.py monitor
```

烧录并同时查看日志：

```bash
idf.py flash monitor
```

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

**LED控制命令（PC -> 设备）：**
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
