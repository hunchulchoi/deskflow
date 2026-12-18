/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace deskflow::tailscale {

enum class StatusKind : int
{
  Starting = 1,
  AuthUrl = 2,
  Ready = 3,
  Error = 4,
  Stopped = 5,
};

struct NodeReadyInfo
{
  std::string hostname;
  std::string ip;
};

struct AcceptResult
{
  int64_t connId = -1;
  std::string peerInfo;
};

using StatusCallback = std::function<void(StatusKind kind, const std::string &detail)>;

class ITailscaleTransport
{
public:
  virtual ~ITailscaleTransport() = default;

  virtual int64_t startNode(
      const std::string &hostname, const std::string &stateDir, StatusCallback cb, std::string &errOut
  ) = 0;
  virtual bool waitNodeReady(int64_t nodeId, int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut) = 0;
  virtual void stopNode(int64_t nodeId) = 0;

  virtual int64_t listen(int64_t nodeId, int port, std::string &errOut) = 0;
  virtual AcceptResult accept(int64_t listenerId, std::string &errOut) = 0;
  virtual void closeListener(int64_t listenerId) = 0;

  virtual int64_t dial(int64_t nodeId, const std::string &host, int port, int timeoutMs, std::string &errOut) = 0;

  virtual int read(int64_t connId, void *buf, int len, std::string &errOut) = 0;
  virtual int write(int64_t connId, const void *buf, int len, std::string &errOut) = 0;
  virtual void closeRead(int64_t connId) = 0;
  virtual void closeWrite(int64_t connId) = 0;
  virtual void closeConn(int64_t connId) = 0;
};

} // namespace deskflow::tailscale
