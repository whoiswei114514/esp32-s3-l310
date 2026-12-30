# ESP32-S3 · Epson L310 网络打印

用 ESP32-S3 的原生 USB Host 连接 **Epson L310**。电脑可使用原厂驱动提交 RAW 数据，手机和浏览器可通过 IPP 发送彩色或灰度光栅。生产固件检查 USB 标识、机型和端点，其他打印机无法接收打印任务。

**0.10.0-l310-escp2 · 实验版**：新的 ESC/P2 渲染器通过了主机模拟，尚未在 L310 上验证喷嘴位置、走纸和实际色彩。建议先用一张小色块图确认对位。已有原厂 `.prn` 直通不经过该渲染器。

| 入口 | 用途 |
| --- | --- |
| 网页 `http://192.168.4.1:18080/` | 连接 `L310-Direct-XXXX` 后管理任务、上传图片和调节 CMY |
| IPP `/ipp/print`，端口 `18631` | A4、300/600 dpi 的 URF 或 PWG，输出 360 dpi |
| RAW TCP `9100` | 原厂驱动已生成的 L310 打印流 |

初始热点密码为 `12345678`，首次连接后可在网页修改。默认按北京时间周一至周五 01:00–08:00 暂缓新任务，周末不限制。未校时或时间失效时放行。详见[使用说明](README.zh-CN.md)。

## 源码与硬件

- [PCB、原理图和导入说明](hardware/README.md) · [下载嘉立创EDA工程](hardware/L310.epro2)
- [ESC/P2 协议、颜色和验证边界](docs/L310-ESC-P2.md)
- [固件入口](src/main.cpp) · [光栅转换](src/l310_escp2.cpp) · [打印状态机](src/state.cpp)

## 构建和离线验证

使用 PlatformIO Core、CMake 3.20+ 和支持 C++17 的 GCC。以下命令仅编译和执行主机测试。

```sh
pio run -e l310_production
cmake -S test/renderer -B build/renderer -DCMAKE_BUILD_TYPE=Release
cmake --build build/renderer --config Release
ctest --test-dir build/renderer -C Release --output-on-failure
```

Windows 可用 MSYS2 UCRT64 和 Ninja，在 CMake 配置命令末尾加 `-G Ninja`。PowerShell 执行 `./test/run.ps1` 可验证打印状态机、USB 传输、限时及故障恢复。测试网页需安装 Playwright 和 Chromium，运行 `node test/web_ui.cjs`。

## 授权

自有固件、网页及测试：[MIT](LICENSE)。硬件设计：[CC BY 4.0](hardware/LICENSE-CC-BY-4.0.txt)。署名 **L310 contributors**。第三方组件见 [LICENSES.md](LICENSES.md)。这是独立项目，与 Epson 无隶属关系。
