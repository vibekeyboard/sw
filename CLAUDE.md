当前项目的名称叫 Vibe Keyboard, 核心设计目标是提供 Claude Code 一个外接式的操作物理设备以加速用户Vibe coding 的体验。

在设备连接的 PC 上会有一个 Bridge Server 用来完成 Claude Code 和硬件设备的通信，**目前项目的阶段在硬件设备的 UI 交互上**

当前项目是一个 ESP32-S2F 为主控的带屏幕的 8 键机械键盘、 一个3脚拨轮开关, 每个机械键盘上有一个 WS2816 的灯，并且ESP32-S2 连接到主机上表现为一个 USB 串口设备以供通信。

软件使用 esp-idf, 屏幕 UI 使用 lvgl，相关外设的驱动请你优先搜索 Github 看是否有现成的，如果没有再单独实现。

硬件平台的 IO 连接说明在 `hardware.md` 中。

ESP32-S2 的串口已连接，可以直接下载固件和调试，串口设备 `/dev/cu.usbserial-5B0B0251311`。如果不涉及字库之类的烧写，可每次只写 app 而不是整个 flash.

Claude Code 参考代码: /Users/latyas/workspace/facai-dev/package/cli2.js
