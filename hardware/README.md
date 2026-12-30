# L310 硬件工程

使用嘉立创EDA专业版的本地工程导入功能打开 [L310.epro2](L310.epro2)。导出版本为 4.1.148，包含原理图、PCB1、面板及工程内的元件定义。文件来自设计者提供的原始导出，仅将文件名简化为 `L310.epro2`。

- 主控：ESP32-S3-WROOM-1-N16R8。模组 13、14 号焊盘分别接 `USB_DM` 和 `USB_DP`，与固件原生 USB Host 的 GPIO19、GPIO20 对应。
- USB 数据接口：Type-C 的 A7/B7 接 DM，A6/B6 接 DP。调试串口和接打印机的 USB 数据口用途不同。
- 生产固件沿用 8 MiB 分区表，只使用模组 Flash 的前 8 MiB。已有设备需要核对实际分区布局，不能仅凭模组容量判断应用槽地址。

原始工程 SHA-256：`3ee05dfff1809099b6a3a8d25ca2512f13b9a9741a0e77831930d7463bfd51b7`。
本仓库核对了归档结构及 USB 网络名称，未完成制造检查、打板或电气测试。

## 授权

© 2026 L310 contributors。自有原理图、PCB、面板设计和本目录说明按 [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) 共享（[许可全文](LICENSE-CC-BY-4.0.txt)）。
引用时请注明作者、[原始工程](https://github.com/whoiswei114514/esp32-s3-l310/tree/main/hardware)、许可及修改情况。第三方器件库、商标等权利归原权利人。
