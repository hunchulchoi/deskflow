/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "net/IListenSocket.h"
#include "tailscale/TailscaleNode.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

class IEventQueue;

namespace deskflow::tailscale {

class TailscaleListenSocket final : public IListenSocket
{
public:
  TailscaleListenSocket(IEventQueue *events, std::shared_ptr<TailscaleNode> node);
  ~TailscaleListenSocket() override;

  TailscaleListenSocket(const TailscaleListenSocket &) = delete;
  TailscaleListenSocket &operator=(const TailscaleListenSocket &) = delete;

  // ISocket overrides
  void bind(const NetworkAddress &addr) override;
  void close() override;
  void *getEventTarget() const override;

  // IListenSocket overrides
  std::unique_ptr<IDataSocket> accept() override;

private:
  void acceptLoop(int port);

  IEventQueue *m_events = nullptr;
  std::shared_ptr<TailscaleNode> m_node;

  std::mutex m_mutex;
  int64_t m_listenerId = -1;
  std::deque<AcceptResult> m_pending;
  std::atomic<bool> m_closing{false};
  std::thread m_acceptThread;
};

} // namespace deskflow::tailscale
