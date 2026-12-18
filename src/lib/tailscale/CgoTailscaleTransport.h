/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "tailscale/ITailscaleTransport.h"

#include <memory>
#include <mutex>
#include <unordered_map>

namespace deskflow::tailscale {

class CgoTailscaleTransport final : public ITailscaleTransport
{
public:
  CgoTailscaleTransport() = default;
  ~CgoTailscaleTransport() override = default;

  int64_t startNode(
      const std::string &hostname, const std::string &stateDir, StatusCallback cb, std::string &errOut
  ) override;
  bool waitNodeReady(int64_t nodeId, int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut) override;
  void stopNode(int64_t nodeId) override;

  int64_t listen(int64_t nodeId, int port, std::string &errOut) override;
  AcceptResult accept(int64_t listenerId, std::string &errOut) override;
  void closeListener(int64_t listenerId) override;

  int64_t dial(int64_t nodeId, const std::string &host, int port, int timeoutMs, std::string &errOut) override;

  int read(int64_t connId, void *buf, int len, std::string &errOut) override;
  int write(int64_t connId, const void *buf, int len, std::string &errOut) override;
  void closeRead(int64_t connId) override;
  void closeWrite(int64_t connId) override;
  void closeConn(int64_t connId) override;

private:
  struct CallbackBox
  {
    StatusCallback cb;
  };

  static void statusTrampoline(int kind, const char *detail, void *userData);

  std::mutex m_cbMutex;
  std::unordered_map<int64_t, std::unique_ptr<CallbackBox>> m_callbacks;
};

} // namespace deskflow::tailscale
