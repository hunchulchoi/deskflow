/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "tailscale/ITailscaleTransport.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace deskflow::tailscale {

class TailscaleNode
{
public:
  explicit TailscaleNode(std::shared_ptr<ITailscaleTransport> transport);
  ~TailscaleNode();

  TailscaleNode(const TailscaleNode &) = delete;
  TailscaleNode &operator=(const TailscaleNode &) = delete;

  void setStatusObserver(StatusCallback cb);

  bool start(const std::string &hostname, const std::string &stateDir, std::string &errOut);
  bool waitReady(int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut) const;
  void stop();

  int64_t nodeId() const;
  bool isStarted() const;
  std::shared_ptr<ITailscaleTransport> transport() const;

private:
  std::shared_ptr<ITailscaleTransport> m_transport;
  mutable std::mutex m_mutex;
  StatusCallback m_observer;
  std::atomic<int64_t> m_nodeId{-1};
};

} // namespace deskflow::tailscale
