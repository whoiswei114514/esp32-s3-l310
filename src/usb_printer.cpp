#include "services.h"
#include "state.h"
#include "probe.h"
#include "runtime_diagnostics.h"
#include "persistent_log.h"

#include <string.h>
#include <new>
#include "usb/usb_host.h"
#include "esp_intr_alloc.h"

namespace app {
namespace {
void usbText(const usb_str_desc_t* descriptor, char* target, size_t capacity) {
  size_t used = 0;
  if (descriptor && descriptor->bLength >= 2 && descriptor->bDescriptorType == 3) {
    const size_t units = (descriptor->bLength - 2) / 2;
    for (size_t i = 0; i < units; ++i) {
      uint32_t code = descriptor->wData[i];
      if (code >= 0xd800 && code <= 0xdbff && i + 1 < units &&
          descriptor->wData[i + 1] >= 0xdc00 && descriptor->wData[i + 1] <= 0xdfff) {
        code = 0x10000 + ((code - 0xd800) << 10) + descriptor->wData[++i] - 0xdc00;
      } else if (code < 32 || (code >= 0xd800 && code <= 0xdfff)) {
        code = '?';
      }
      char encoded[4];
      const size_t bytes = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
      if (used + bytes >= capacity) break;
      if (bytes == 1) encoded[0] = code;
      else {
        for (size_t j = bytes - 1; j > 0; --j) {
          encoded[j] = 0x80 | (code & 0x3f);
          code >>= 6;
        }
        encoded[0] = (bytes == 2 ? 0xc0 : bytes == 3 ? 0xe0 : 0xf0) | code;
      }
      memcpy(target + used, encoded, bytes);
      used += bytes;
    }
  }
  if (capacity) target[used] = '\0';
}

const char* transferName(usb_transfer_status_t status) {
  switch (status) {
    case USB_TRANSFER_STATUS_COMPLETED: return "COMPLETED";
    case USB_TRANSFER_STATUS_TIMED_OUT: return "TIMED_OUT";
    case USB_TRANSFER_STATUS_CANCELED: return "CANCELED";
    case USB_TRANSFER_STATUS_STALL: return "STALL";
    case USB_TRANSFER_STATUS_OVERFLOW: return "OVERFLOW";
    case USB_TRANSFER_STATUS_NO_DEVICE: return "NO_DEVICE";
    default: return "ERROR";
  }
}

class UsbPrinter {
 public:
  void run() {
    usb_host_client_config_t config = {};
    config.is_synchronous = false;
    config.max_num_event_msg = 8;
    config.async.client_event_callback = clientEvent;
    config.async.callback_arg = this;
    const esp_err_t error = usb_host_client_register(&config, &client_);
    runtime_diag::note("client_register", error);
    if (error != ESP_OK) {
      setFault("USB client registration failed");
      logf("ERROR", "usb_host_client_register: %s", esp_err_to_name(error));
      vTaskDelete(nullptr);
      return;
    }
    printer_.hostReady = true;
    state.setPrinter(printer_);
    logf("INFO", "USB Host client ready; native D-=GPIO19, D+=GPIO20");

    // 兼顾“先插打印机、后启动固件”的场景，不只依赖 NEW_DEV 通知。
    uint8_t addresses[4] = {};
    int count = 0;
    usb_host_device_addr_list_fill(4, addresses, &count);
    if (count) pendingAddress_ = addresses[0];

    for (;;) {
      // 回调也在本任务执行。不能在回调里等待另一 USB 回调。
      runtime_diag::clientEnter();
      const esp_err_t handled = usb_host_client_handle_events(client_, 0);
      pump();
      runtime_diag::clientExit(handled);
      vTaskDelay(1);
    }
  }

 private:
  enum class ControlKind { None, DeviceId, PortStatus };
  usb_host_client_handle_t client_ = nullptr;
  usb_device_handle_t device_ = nullptr;
  usb_transfer_t* output_ = nullptr;
  usb_transfer_t* input_ = nullptr;
  usb_transfer_t* control_ = nullptr;
  Printer printer_;
  TransportSnapshot view_;
  uint8_t pendingAddress_ = 0;
  bool claimed_ = false;
  bool detaching_ = false;
  bool outBusy_ = false;
  bool inBusy_ = false;
  bool controlBusy_ = false;
  bool outCancel_ = false;
  bool inCancel_ = false;
  bool controlTimedOut_ = false;
  bool idRequested_ = false;
  uint32_t outJobId_ = 0;
  uint32_t controlStartedMs_ = 0;
  uint32_t lastStatusMs_ = 0;
  uint32_t lastReportMs_ = 0;
  uint32_t lastFinishedId_ = 0;
  ControlKind controlKind_ = ControlKind::None;

  static void clientEvent(const usb_host_client_event_msg_t* event, void* argument) {
    auto* self = static_cast<UsbPrinter*>(argument);
    if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
      runtime_diag::note("usb_new_device", event->new_dev.address);
      self->pendingAddress_ = event->new_dev.address;
    } else if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE &&
               event->dev_gone.dev_hdl == self->device_) {
      self->detaching_ = true;
      runtime_diag::note("usb_disconnected");
      self->printer_.connected = false;
      self->printer_.ready = false;
      self->printer_.statusValid = false;
      probe.disconnected();
      snprintf(self->printer_.error, sizeof(self->printer_.error),
               "USB 已断开；检查打印机电源、OTG 线和 VBUS");
      state.setPrinter(self->printer_);
      logf("WARN", "USB device disconnected");
    }
  }

  void setFault(const char* message) {
    printer_.fault = true;
    printer_.ready = false;
    snprintf(printer_.error, sizeof(printer_.error), "%s", message);
    state.setPrinter(printer_);
  }

  void openDevice(uint8_t address) {
    runtime_diag::note("device_open_enter", address);
    const esp_err_t opened = usb_host_device_open(client_, address, &device_);
    runtime_diag::note("device_open_exit", opened);
    if (opened != ESP_OK) {
      device_ = nullptr;
      logf("WARN", "USB open address=%u: %s", address, esp_err_to_name(opened));
      return;
    }
    ::new (static_cast<void*>(&printer_)) Printer{};
    printer_.hostReady = true;
    const usb_device_desc_t* descriptor = nullptr;
    const usb_config_desc_t* configuration = nullptr;
    usb_device_info_t info = {};
    esp_err_t error = usb_host_get_device_descriptor(device_, &descriptor);
    if (error == ESP_OK) error = usb_host_get_active_config_descriptor(device_, &configuration);
    if (error == ESP_OK) error = usb_host_device_info(device_, &info);
    runtime_diag::note("descriptors_read", error);
    if (error != ESP_OK || !descriptor || !configuration) {
      closeUnclaimed("读取 USB 描述符失败");
      return;
    }
    printer_.vid = descriptor->idVendor;
    printer_.pid = descriptor->idProduct;
    runtime_diag::note("usb_identity", printer_.vid, printer_.pid);
    logf("INFO", "USB address=%u VID=%04X PID=%04X speed=%s", address,
         printer_.vid, printer_.pid, info.speed == USB_SPEED_FULL ? "FULL/12Mbps" : "LOW");
    runtime_diag::note("usb_identity_logged");

    if (kPhotoTest || kProduction) usbText(info.str_desc_product, printer_.model, sizeof(printer_.model));
    if (kProbeOnly) {
      char manufacturer[96], product[96], serial[96];
      runtime_diag::note("usb_mfg_begin");
      usbText(info.str_desc_manufacturer, manufacturer, sizeof(manufacturer));
      runtime_diag::note("usb_mfg_done");
      runtime_diag::note("usb_product_begin");
      usbText(info.str_desc_product, product, sizeof(product));
      runtime_diag::note("usb_product_done");
      runtime_diag::note("usb_serial_begin");
      usbText(info.str_desc_serial_num, serial, sizeof(serial));
      runtime_diag::note("usb_serial_done");
      probe.device(descriptor->val, configuration->val, configuration->wTotalLength,
                   address, info.speed, info.bConfigurationValue,
                   manufacturer, product, serial);
      l310::ProbeConfiguration parsed;
      const bool valid = l310::inspectProbeConfiguration(
          configuration->val, configuration->wTotalLength, parsed, printer_.interface);
      printer_.connected = true;
      if (!valid || !printer_.interface.valid) {
        snprintf(printer_.error, sizeof(printer_.error),
                 "USB 描述符已记录，未找到可查询的标准打印机接口");
        state.setPrinter(printer_);
        logf("INFO", "PROBE captured descriptors; no standard Printer Class interface");
        return;
      }
    }
    // Full Speed 最大 Bulk 包长为 64。拒绝 HID、存储设备及协议 3。
    if (!kProbeOnly && (info.speed != USB_SPEED_FULL ||
        !l310::findPrinterInterface(configuration->val, configuration->wTotalLength,
                                     printer_.interface))) {
      closeUnclaimed("未找到协议 1/2、alt=0 的标准 USB Printer Bulk 接口");
      return;
    }
    runtime_diag::note("interface_claim_enter", printer_.interface.number);
    error = usb_host_interface_claim(client_, device_, printer_.interface.number,
                                     printer_.interface.alternate);
    runtime_diag::note("interface_claim_exit", error);
    if (error != ESP_OK) {
      closeUnclaimed("USB 打印机接口占用失败");
      return;
    }
    claimed_ = true;
    if (!kProbeOnly) error = usb_host_transfer_alloc(kUsbChunk, 0, &output_);
    if (!kProbeOnly && error == ESP_OK && printer_.interface.inAddress) {
      error = usb_host_transfer_alloc(kReplyChunk, 0, &input_);
    }
    if (error == ESP_OK) {
      error = usb_host_transfer_alloc(USB_SETUP_PACKET_SIZE + kDeviceIdRequest, 0, &control_);
    }
    if (error != ESP_OK) {
      logf("ERROR", "USB transfer allocation: %s", esp_err_to_name(error));
      setFault("USB DMA 传输缓冲区分配失败");
      detaching_ = true;
      return;
    }

    if (output_) {
      output_->device_handle = device_;
      output_->bEndpointAddress = printer_.interface.outAddress;
      output_->callback = outputDone;
      output_->context = this;
      output_->flags = 0;
    }
    if (input_) {
      input_->device_handle = device_;
      input_->bEndpointAddress = printer_.interface.inAddress;
      input_->callback = inputDone;
      input_->context = this;
      // 一次读取一个 MPS，避免等满 512 字节或 ZLP 才交付 64 字节回复。
      input_->num_bytes = printer_.interface.inMaxPacket;
      input_->flags = 0;
    }
    control_->device_handle = device_;
    control_->bEndpointAddress = 0;
    control_->callback = controlDone;
    control_->context = this;
    control_->flags = 0;
    printer_.connected = true;
    printer_.ready = true;
    idRequested_ = false;
    controlTimedOut_ = false;
    lastStatusMs_ = millis() - kStatusPeriodMs;
    state.setPrinter(printer_);
    logf("INFO", "Printer interface=%u protocol=%u OUT=0x%02X IN=0x%02X MPS=%u",
         printer_.interface.number, printer_.interface.protocol,
         printer_.interface.outAddress, printer_.interface.inAddress,
         printer_.interface.outMaxPacket);
  }

  void closeUnclaimed(const char* reason) {
    if (kProbeOnly) {
      probe.deviceId(nullptr, 0, reason);
      probe.disconnected();
    }
    snprintf(printer_.error, sizeof(printer_.error), "%s", reason);
    state.setPrinter(printer_);
    logf("WARN", "%s", reason);
    usb_host_device_close(client_, device_);
    device_ = nullptr;
  }

  void cancelEndpoint(uint8_t address, bool& cancelFlag) {
    if (!address || cancelFlag) return;
    cancelFlag = true;
    const esp_err_t halt = usb_host_endpoint_halt(device_, address);
    const esp_err_t flush = usb_host_endpoint_flush(device_, address);
    if (halt != ESP_OK || flush != ESP_OK) {
      logf("WARN", "USB cancel ep=0x%02X halt=%s flush=%s", address,
           esp_err_to_name(halt), esp_err_to_name(flush));
    }
    // 不在这里释放或复用 transfer；等待取消完成回调后再处理。
  }

  void closeDetached() {
    if (outBusy_ || inBusy_ || controlBusy_) return;
    usb_host_transfer_free(output_);
    usb_host_transfer_free(input_);
    usb_host_transfer_free(control_);
    output_ = input_ = control_ = nullptr;
    if (claimed_) {
      const esp_err_t released = usb_host_interface_release(client_, device_,
                                                           printer_.interface.number);
      if (released != ESP_OK) {
        logf("ERROR", "USB release: %s; reconnect or reboot", esp_err_to_name(released));
        return;
      }
      claimed_ = false;
    }
    const esp_err_t closed = usb_host_device_close(client_, device_);
    if (closed != ESP_OK) {
      logf("ERROR", "USB close: %s", esp_err_to_name(closed));
      return;
    }
    device_ = nullptr;
    claimed_ = false;
    detaching_ = false;
    outCancel_ = inCancel_ = false;
    ::new (static_cast<void*>(&printer_)) Printer{};
    printer_.hostReady = true;
    snprintf(printer_.error, sizeof(printer_.error), "等待 USB 打印机");
    state.setPrinter(printer_);
  }

  bool sendControl(ControlKind kind) {
    if (!control_ || controlBusy_ || detaching_ || printer_.fault) return false;
    if (!runtime_diag::classReadsEnabled()) return false;
    memset(control_->data_buffer, 0, control_->data_buffer_size);
    auto* setup = reinterpret_cast<usb_setup_packet_t*>(control_->data_buffer);
    setup->bmRequestType = 0xA1;  // Device-to-host / Class / Interface。
    setup->bRequest = kind == ControlKind::DeviceId ? 0 : 1;
    setup->wValue = 0;  // 当前支持首个配置，GET_DEVICE_ID 使用配置索引而非配置值。
    setup->wIndex = kind == ControlKind::DeviceId
                        ? static_cast<uint16_t>(printer_.interface.number << 8) |
                              printer_.interface.alternate
                        : printer_.interface.number;
    setup->wLength = kind == ControlKind::DeviceId ? kDeviceIdRequest : 1;
    control_->num_bytes = USB_SETUP_PACKET_SIZE + setup->wLength;
    // IDF 4.4 的 timeout_ms 尚未实现，不能依赖赋值来防止永久等待。
    control_->timeout_ms = 0;
    controlKind_ = kind;
    controlBusy_ = true;
    controlStartedMs_ = millis();
    runtime_diag::note("class_read_submit", setup->bRequest, setup->wLength);
    const esp_err_t result = usb_host_transfer_submit_control(client_, control_);
    if (result != ESP_OK) runtime_diag::note("class_submit_failed", result);
    if (result != ESP_OK) {
      controlBusy_ = false;
      controlKind_ = ControlKind::None;
      logf("WARN", "Printer class request: %s", esp_err_to_name(result));
      if (kind == ControlKind::DeviceId) probe.deviceId(nullptr, 0, esp_err_to_name(result));
      else probe.portStatus(false, 0, esp_err_to_name(result));
      return false;
    }
    return true;
  }

  static void outputDone(usb_transfer_t* transfer) {
    auto* self = static_cast<UsbPrinter*>(transfer->context);
    self->outBusy_ = false;
    const bool okay = transfer->status == USB_TRANSFER_STATUS_COMPLETED &&
                      transfer->actual_num_bytes > 0 &&
                      transfer->actual_num_bytes <= transfer->num_bytes;
    char error[128];
    snprintf(error, sizeof(error), "USB OUT %s，实际字节=%d；需处理打印机后继续",
             transferName(transfer->status), transfer->actual_num_bytes);
    state.completeOutput(self->outJobId_, okay,
                         transfer->actual_num_bytes > 0 ? transfer->actual_num_bytes : 0,
                         transfer->num_bytes, error);
    if (kProduction) {
      logf("TRACE", "USB OUT job=%lu status=%s requested=%d actual=%d",
           static_cast<unsigned long>(self->outJobId_), transferName(transfer->status),
           transfer->num_bytes, transfer->actual_num_bytes);
    }
    if (!okay && !self->outCancel_ && !self->detaching_) {
      self->setFault(error);
      logf("ERROR", "%s", error);
    }
    if (self->outCancel_ && !self->detaching_) {
      usb_host_endpoint_clear(self->device_, self->printer_.interface.outAddress);
    }
    self->outCancel_ = false;
  }

  static void inputDone(usb_transfer_t* transfer) {
    auto* self = static_cast<UsbPrinter*>(transfer->context);
    self->inBusy_ = false;
    const bool okay = transfer->status == USB_TRANSFER_STATUS_COMPLETED &&
                      transfer->actual_num_bytes >= 0 &&
                      transfer->actual_num_bytes <= transfer->num_bytes;
    char error[128];
    snprintf(error, sizeof(error), "USB IN %s", transferName(transfer->status));
    state.completeInput(transfer->data_buffer,
                        transfer->actual_num_bytes > 0 ? transfer->actual_num_bytes : 0,
                        okay, self->inCancel_ || self->detaching_, error);
    if (kProduction) {
      logf("TRACE", "USB IN status=%s requested=%d actual=%d",
           transferName(transfer->status), transfer->num_bytes, transfer->actual_num_bytes);
    }
    if (!okay && !self->inCancel_ && !self->detaching_) {
      self->setFault(error);
      logf("ERROR", "%s", error);
    }
    if (self->inCancel_ && !self->detaching_) {
      usb_host_endpoint_clear(self->device_, self->printer_.interface.inAddress);
    }
    self->inCancel_ = false;
  }

  static void controlDone(usb_transfer_t* transfer) {
    auto* self = static_cast<UsbPrinter*>(transfer->context);
    const ControlKind kind = self->controlKind_;
    runtime_diag::note("class_read_done", transfer->status, transfer->actual_num_bytes);
    if (kProduction) {
      logf("DEBUG", "USB class reply kind=%u status=%s actual=%d",
           unsigned(kind), transferName(transfer->status), transfer->actual_num_bytes);
    }
    self->controlBusy_ = false;
    self->controlKind_ = ControlKind::None;
    if (self->detaching_ || self->controlTimedOut_) return;
    // 此固定版本的 HCD actual_num_bytes 包含 8 字节 SETUP。
    const int count = transfer->actual_num_bytes - USB_SETUP_PACKET_SIZE;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED || count <= 0) {
      if (kind == ControlKind::PortStatus) {
        probe.portStatus(false, 0, transferName(transfer->status));
        self->printer_.statusValid = false;
        self->printer_.statusUnsupported = true;
        logf("WARN", "GET_PORT_STATUS unavailable: %s", transferName(transfer->status));
      } else {
        probe.deviceId(nullptr, 0, transferName(transfer->status));
        logf("WARN", "GET_DEVICE_ID unavailable: %s", transferName(transfer->status));
      }
      state.setPrinter(self->printer_);
      return;
    }
    if (kind == ControlKind::DeviceId) {
      probe.deviceId(transfer->data_buffer + USB_SETUP_PACKET_SIZE, count, nullptr);
      l310::decodeDeviceId(transfer->data_buffer + USB_SETUP_PACKET_SIZE, count,
                          self->printer_.deviceId, sizeof(self->printer_.deviceId),
                          self->printer_.idTruncated);
      char model[sizeof(self->printer_.model)] = {};
      if (l310::deviceIdField(self->printer_.deviceId, "MDL", model, sizeof(model)) ||
          l310::deviceIdField(self->printer_.deviceId, "MODEL", model, sizeof(model))) {
        snprintf(self->printer_.model, sizeof(self->printer_.model), "%s", model);
      }
      if (!l310::deviceIdField(self->printer_.deviceId, "CMD",
                               self->printer_.commands, sizeof(self->printer_.commands)))
        l310::deviceIdField(self->printer_.deviceId, "COMMAND SET",
                            self->printer_.commands, sizeof(self->printer_.commands));
      logf("INFO", "IEEE1284 ID: %s", self->printer_.deviceId);
    } else {
      const uint8_t bits = transfer->data_buffer[USB_SETUP_PACKET_SIZE];
      probe.portStatus(true, bits, nullptr);
      if (!self->printer_.statusValid || bits != self->printer_.portBits) {
        const auto decoded = l310::decodePortStatus(bits);
        logf("INFO", "Printer status=0x%02X paperEmpty=%u selected=%u noError=%u",
             bits, decoded.paperEmpty, decoded.selected, decoded.noError);
      }
      self->printer_.portBits = bits;
      self->printer_.statusValid = true;
      self->printer_.statusMs = millis();
    }
    state.setPrinter(self->printer_);
  }

  void pump() {
    const uint32_t now = millis();
    state.transportSnapshot(view_);
    if (detaching_ && device_) {
      if (outBusy_) cancelEndpoint(printer_.interface.outAddress, outCancel_);
      if (inBusy_) cancelEndpoint(printer_.interface.inAddress, inCancel_);
      // EP0 没有公开的取消接口；拔插会让 Host 回收控制请求。
      closeDetached();
    }
    if (!device_ && pendingAddress_) {
      const uint8_t address = pendingAddress_;
      pendingAddress_ = 0;
      openDevice(address);
    }
    if (device_ && claimed_ && !detaching_) {
      if (controlBusy_ && !controlTimedOut_ &&
          l310::elapsed(now, controlStartedMs_, kControlWatchdogMs)) {
        controlTimedOut_ = true;
        if (controlKind_ == ControlKind::DeviceId) probe.deviceId(nullptr, 0, "EP0 timeout");
        else probe.portStatus(false, 0, "EP0 timeout");
        setFault("USB 控制请求超时；请拔插打印机 USB，不可复用在途缓冲区");
        logf("ERROR", "USB EP0 watchdog; unplug printer to complete outstanding request");
      }
      if (outBusy_ && !outCancel_ &&
          l310::elapsed(now, view_.outStartedMs, kOutWatchdogMs)) {
        setFault("USB 发送等待超过 120 秒；检查缺纸、打印机电源或线缆");
        cancelEndpoint(printer_.interface.outAddress, outCancel_);
      }
      if (view_.abortRequested) {
        if (outBusy_) cancelEndpoint(printer_.interface.outAddress, outCancel_);
        if (inBusy_) cancelEndpoint(printer_.interface.inAddress, inCancel_);
      } else if (view_.inputClosed && !view_.queued && !outBusy_ && inBusy_) {
        // 空闲 IN 可长期 NAK；任务结束时必须主动取消，不能把它当成断线。
        cancelEndpoint(printer_.interface.inAddress, inCancel_);
      }

      if (runtime_diag::classReadsEnabled() &&
          !controlBusy_ && !printer_.fault && !view_.storageBusy) {
        if (!idRequested_ && !view_.active) {
          idRequested_ = true;
          sendControl(ControlKind::DeviceId);
        } else if (idRequested_ && !printer_.statusUnsupported &&
                   l310::elapsed(now, lastStatusMs_, kStatusPeriodMs)) {
          lastStatusMs_ = now;
          sendControl(ControlKind::PortStatus);
        }
      }
      if (!kProbeOnly && !outBusy_ && !outCancel_ && !printer_.fault && output_) {
        const size_t count = state.prepareOutput(output_->data_buffer, kUsbChunk, outJobId_);
        if (count) {
          output_->num_bytes = count;
          outBusy_ = true;
          const esp_err_t sent = usb_host_transfer_submit(output_);
          if (sent != ESP_OK) {
            outBusy_ = false;
            state.completeOutput(outJobId_, false, 0, count, esp_err_to_name(sent));
            setFault("USB Bulk OUT 提交失败；请重新拔插打印机");
            logf("ERROR", "USB OUT submit: %s", esp_err_to_name(sent));
          }
        }
      }
      if (!kProbeOnly && input_ && !inBusy_ && !inCancel_ && !printer_.fault && state.prepareInput()) {
        inBusy_ = true;
        const esp_err_t received = usb_host_transfer_submit(input_);
        if (received != ESP_OK) {
          inBusy_ = false;
          state.completeInput(nullptr, 0, false, false, esp_err_to_name(received));
          setFault("USB Bulk IN 提交失败；请重新拔插打印机");
        }
      }
    }
    state.finishIfPossible();
    state.transportSnapshot(view_);
    const bool detailed = persistent_log::level() >= unsigned(l310::LogLevel::Debug);
    if (view_.active && l310::elapsed(now, lastReportMs_, !kProduction || detailed ? 1000 : 10000)) {
      lastReportMs_ = now;
      logf(detailed ? "DEBUG" : "INFO", "Job #%lu RX=%llu USB=%llu queued=%u/%u waitMax=%lu replies=%llu",
           static_cast<unsigned long>(view_.job.id), view_.job.received,
           view_.job.forwarded, static_cast<unsigned>(view_.queued),
           static_cast<unsigned>(view_.capacity), static_cast<unsigned long>(view_.job.usbOutMaxMs),
           view_.job.replied);
    } else if (!view_.active && view_.job.id && view_.job.id != lastFinishedId_) {
      lastFinishedId_ = view_.job.id;
      logf("INFO", "Job #%lu %s: %s", static_cast<unsigned long>(view_.job.id),
           phaseName(view_.job.phase), view_.job.reason);
    }
  }
};

UsbPrinter printerClient;

void daemonTask(void*) {
  for (;;) {
    uint32_t flags = 0;
    runtime_diag::daemonEnter();
    const esp_err_t result = usb_host_lib_handle_events(pdMS_TO_TICKS(20), &flags);
    if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    runtime_diag::daemonExit(result);
    if (runtime_diag::cooperativeUsb()) vTaskDelay(1);
  }
}

void clientTask(void*) { printerClient.run(); }
}  // namespace

bool startUsbPrinter() {
  usb_host_config_t config = {};
  config.skip_phy_setup = false;
  config.intr_flags = ESP_INTR_FLAG_LEVEL1;
  runtime_diag::note("usb_install_enter", xPortGetCoreID());
  const esp_err_t result = usb_host_install(&config);
  runtime_diag::usbInstalled(result);
  if (result != ESP_OK) {
    Printer printer;
    printer.fault = true;
    snprintf(printer.error, sizeof(printer.error), "USB Host 初始化失败: %s",
             esp_err_to_name(result));
    state.setPrinter(printer);
    logf("ERROR", "%s", printer.error);
    return false;
  }
  TaskHandle_t daemon = nullptr;
  if (xTaskCreatePinnedToCore(daemonTask, "usb_daemon", 4096, nullptr, 2,
                              &daemon, 0) != pdPASS) {
    runtime_diag::usbInstalled(ESP_ERR_NO_MEM);
    usb_host_uninstall();
    return false;
  }
  if (xTaskCreatePinnedToCore(clientTask, "usb_printer", kUsbClientStackBytes, nullptr, 3,
                              nullptr, 1) != pdPASS) {
    runtime_diag::usbInstalled(ESP_ERR_NO_MEM);
    vTaskDelete(daemon);
    usb_host_uninstall();
    return false;
  }
  return true;
}
}  // namespace app
