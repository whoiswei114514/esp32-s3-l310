#include "services.h"
#include "state.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include "lwip/sockets.h"
#include "lwip/tcp.h"

namespace app {
namespace {
Snapshot view;

bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

bool nonblocking(int socket) {
  const int flags = fcntl(socket, F_GETFL, 0);
  return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}

void rejectClient(int socket) {
  // RAW 没有“繁忙”响应格式。RST 比回送文字安全，文字不能混入打印流。
  linger option = {1, 0};
  setsockopt(socket, SOL_SOCKET, SO_LINGER, &option, sizeof(option));
  close(socket);
}

int createListener() {
  const int socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (socket < 0) return -1;
  int reuse = 1;
  setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(kRawPort);
  if (!nonblocking(socket) ||
      bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(socket, 2) != 0) {
    close(socket);
    return -1;
  }
  return socket;
}

void rawTask(void*) {
  int listener = -1;
  int client = -1;
  uint32_t jobId = 0;
  uint32_t lastActivity = millis();
  uint32_t lastListenAttempt = millis() - 5000;
  uint32_t completionMs = 0;
  bool eof = false;
  uint8_t buffer[kUsbChunk];
  uint8_t reply[kReplyChunk];

  for (;;) {
    const uint32_t now = millis();
    state.snapshot(view);
    if (listener < 0 && view.networkReady() &&
        l310::elapsed(now, lastListenAttempt, 5000)) {
      lastListenAttempt = now;
      listener = createListener();
      logf(listener >= 0 ? "INFO" : "ERROR", "RAW TCP listener port=%u fd=%d errno=%d",
           kRawPort, listener, listener < 0 ? errno : 0);
    }
    if (listener >= 0) {
      sockaddr_in peer = {};
      socklen_t length = sizeof(peer);
      const int incoming = accept(listener, reinterpret_cast<sockaddr*>(&peer), &length);
      if (incoming >= 0) {
        char peerText[24];
        inet_ntop(AF_INET, &peer.sin_addr, peerText, sizeof(peerText));
        uint32_t newId = 0;
        if (client >= 0 || !nonblocking(incoming) || !state.startJob(peerText, newId)) {
          rejectClient(incoming);
          logf("WARN", "RAW client %s rejected: busy / no printer / recovery required", peerText);
        } else {
          client = incoming;
          jobId = newId;
          eof = false;
          completionMs = 0;
          lastActivity = now;
          int noDelay = 1;
          setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
          int receiveBytes = 8192;
          setsockopt(client, SOL_SOCKET, SO_RCVBUF, &receiveBytes, sizeof(receiveBytes));
          logf("INFO", "RAW job #%lu from %s", static_cast<unsigned long>(jobId), peerText);
        }
      }
    }
    if (client >= 0) {
      state.snapshot(view);
      if (view.abortRequested || !view.networkReady()) {
        if (!view.networkReady()) state.abortJob("网络连接中断");
        rejectClient(client);
        client = -1;
        state.tcpClosed(jobId);
      } else {
        if (view.job.phase == JobPhase::Held) {
          const int count = recv(client, buffer, 1, MSG_PEEK | MSG_DONTWAIT);
          if (count == 0 || (count < 0 && !wouldBlock())) {
            state.abortJob(jobId, "发送端在等待确认期间断开；未发送 USB 数据", true);
          }
          // The sender retains the print file; do not consume its stream while held.
          lastActivity = now;
        }
        if (!eof && view.active) {
          const size_t space = state.inputSpace();
          const size_t requested = space < sizeof(buffer) ? space : sizeof(buffer);
          if (requested) {
            // 只读取有空间存放的字节，FIFO 满时让 TCP 接收窗口自然背压。
            const int count = recv(client, buffer, requested, MSG_DONTWAIT);
            if (count > 0) {
              if (!state.appendInput(jobId, buffer, count)) {
                state.abortJob("网络输入缓冲区状态变化，停止当前任务");
              }
              lastActivity = now;
            } else if (count == 0) {
              // recv()==0 前，内核接收队列中的最后一段数据已经被读完。
              eof = true;
              state.inputEof(jobId);
              logf("INFO", "RAW job #%lu TCP EOF; draining USB", static_cast<unsigned long>(jobId));
            } else if (!wouldBlock()) {
              state.abortJob("TCP 接收异常；不能确认客户端是否发送完整任务");
            }
          }
        }
        const size_t pending = state.peekReply(reply, sizeof(reply));
        if (pending) {
          const int sent = send(client, reply, pending, MSG_DONTWAIT);
          if (sent > 0) {
            state.consumeReply(jobId, sent);
            lastActivity = now;
          } else if (sent < 0 && !wouldBlock()) {
            if (!eof) state.abortJob("TCP 双向回传失败");
            close(client);
            client = -1;
            state.tcpClosed(jobId);
            state.discardReplies();
          }
        }
        state.snapshot(view);
        if (client >= 0 && !view.active) {
          if (!completionMs) completionMs = now;
          if (!view.replyQueued || l310::elapsed(now, completionMs, 1000)) {
            close(client);
            client = -1;
            state.tcpClosed(jobId);
            state.discardReplies();
          }
        }
        if (client >= 0 && view.active && !eof &&
            l310::elapsed(now, lastActivity, kTcpIdleMs)) {
          state.abortJob("TCP 连接连续 10 分钟没有进展");
        }
      }
    }
    // 普通 loop 和 USB 回调都不需要等待网络客户端。
    vTaskDelay(1);
  }
}
}  // namespace

bool startRawServer() {
  return xTaskCreatePinnedToCore(rawTask, "raw_print", 8192, nullptr, 2,
                                nullptr, 1) == pdPASS;
}
}  // namespace app
