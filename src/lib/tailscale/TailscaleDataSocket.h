/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "base/EventTypes.h"
#include "io/StreamBuffer.h"
#include "net/IDataSocket.h"
#include "tailscale/TailscaleNode.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class IEventQueue;

namespace deskflow::tailscale {

class TailscaleDataSocket final : public IDataSocket
{
public:
  TailscaleDataSocket(IEventQueue *events, std::shared_ptr<TailscaleNode> node);
  TailscaleDataSocket(
      IEventQueue *events, std::shared_ptr<TailscaleNode> node, int64_t acceptedConnId, std::string peerInfo
  );
  ~TailscaleDataSocket() override;

  TailscaleDataSocket(const TailscaleDataSocket &) = delete;
  TailscaleDataSocket &operator=(const TailscaleDataSocket &) = delete;

  // ISocket overrides
  void bind(const NetworkAddress &addr) override;
  void close() override;
  void *getEventTarget() const override;

  // IStream overrides
  uint32_t read(void *buffer, uint32_t n) override;
  void write(const void *buffer, uint32_t n) override;
  void flush() override;
  void shutdownInput() override;
  void shutdownOutput() override;
  bool isReady() const override;
  bool isFatal() const override;
  uint32_t getSize() const override;

  // IDataSocket overrides
  void connect(const NetworkAddress &addr) override;

private:
  void startIoThreadsLocked();
  void connectLoop(std::string host, int port);
  void readLoop();
  void writeLoop();
  void sendEvent(EventTypes type);
  void sendConnectionFailedEvent(const std::string &reason);

  IEventQueue *m_events = nullptr;
  std::shared_ptr<TailscaleNode> m_node;
  std::string m_peerInfo;

  mutable std::mutex m_mutex;
  std::condition_variable m_writeCv;
  std::condition_variable m_flushedCv;

  StreamBuffer m_inputBuffer;
  StreamBuffer m_outputBuffer;

  int64_t m_connId = -1;
  bool m_readable = false;
  bool m_writable = false;
  bool m_connected = false;
  bool m_fatal = false;
  bool m_ioStarted = false;
  std::atomic<bool> m_closing{false};

  std::thread m_connectThread;
  std::thread m_readThread;
  std::thread m_writeThread;
};

} // namespace deskflow::tailscale
