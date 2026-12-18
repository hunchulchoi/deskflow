/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "tailscale/CgoTailscaleTransport.h"

#include "libdeskflow_tsnet.h"

#include <array>

namespace deskflow::tailscale {

namespace {
constexpr int kBufSize = 512;
}

void CgoTailscaleTransport::statusTrampoline(int kind, const char *detail, void *userData)
{
  auto *box = static_cast<CallbackBox *>(userData);
  if (box != nullptr && box->cb) {
    box->cb(static_cast<StatusKind>(kind), detail != nullptr ? std::string(detail) : std::string{});
  }
}

int64_t CgoTailscaleTransport::startNode(
    const std::string &hostname, const std::string &stateDir, StatusCallback cb, std::string &errOut
)
{
  auto box = std::make_unique<CallbackBox>();
  box->cb = std::move(cb);
  auto *rawBox = box.get();

  std::array<char, kBufSize> errBuf{};
  const int64_t id = ts_node_start(
      const_cast<char *>(hostname.c_str()), const_cast<char *>(stateDir.c_str()), &statusTrampoline, rawBox,
      errBuf.data(), static_cast<int>(errBuf.size())
  );
  if (id <= 0) {
    errOut = errBuf.data();
    return -1;
  }

  std::scoped_lock lock(m_cbMutex);
  m_callbacks[id] = std::move(box);
  return id;
}

bool CgoTailscaleTransport::waitNodeReady(int64_t nodeId, int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut)
{
  std::array<char, kBufSize> hostBuf{};
  std::array<char, kBufSize> ipBuf{};
  std::array<char, kBufSize> errBuf{};
  const int rc = ts_node_wait_ready(
      nodeId, timeoutMs, hostBuf.data(), static_cast<int>(hostBuf.size()), ipBuf.data(),
      static_cast<int>(ipBuf.size()), errBuf.data(), static_cast<int>(errBuf.size())
  );
  if (rc != 0) {
    errOut = errBuf.data();
    return false;
  }
  infoOut.hostname = hostBuf.data();
  infoOut.ip = ipBuf.data();
  return true;
}

void CgoTailscaleTransport::stopNode(int64_t nodeId)
{
  if (nodeId <= 0) {
    return;
  }
  ts_node_stop(nodeId);
  std::scoped_lock lock(m_cbMutex);
  m_callbacks.erase(nodeId);
}

int64_t CgoTailscaleTransport::listen(int64_t nodeId, int port, std::string &errOut)
{
  std::array<char, kBufSize> errBuf{};
  const int64_t id = ts_listen(nodeId, port, errBuf.data(), static_cast<int>(errBuf.size()));
  if (id <= 0) {
    errOut = errBuf.data();
    return -1;
  }
  return id;
}

AcceptResult CgoTailscaleTransport::accept(int64_t listenerId, std::string &errOut)
{
  AcceptResult res;
  std::array<char, kBufSize> peerBuf{};
  std::array<char, kBufSize> errBuf{};
  res.connId = ts_accept(
      listenerId, peerBuf.data(), static_cast<int>(peerBuf.size()), errBuf.data(), static_cast<int>(errBuf.size())
  );
  if (res.connId <= 0) {
    errOut = errBuf.data();
    res.connId = -1;
    return res;
  }
  res.peerInfo = peerBuf.data();
  return res;
}

void CgoTailscaleTransport::closeListener(int64_t listenerId)
{
  if (listenerId > 0) {
    ts_listener_close(listenerId);
  }
}

int64_t CgoTailscaleTransport::dial(
    int64_t nodeId, const std::string &host, int port, int timeoutMs, std::string &errOut
)
{
  std::array<char, kBufSize> errBuf{};
  const int64_t id = ts_dial(
      nodeId, const_cast<char *>(host.c_str()), port, timeoutMs, errBuf.data(), static_cast<int>(errBuf.size())
  );
  if (id <= 0) {
    errOut = errBuf.data();
    return -1;
  }
  return id;
}

int CgoTailscaleTransport::read(int64_t connId, void *buf, int len, std::string &errOut)
{
  std::array<char, kBufSize> errBuf{};
  const int n = ts_conn_read(connId, buf, len, errBuf.data(), static_cast<int>(errBuf.size()));
  if (n < 0) {
    errOut = errBuf.data();
  }
  return n;
}

int CgoTailscaleTransport::write(int64_t connId, const void *buf, int len, std::string &errOut)
{
  std::array<char, kBufSize> errBuf{};
  const int n = ts_conn_write(connId, const_cast<void *>(buf), len, errBuf.data(), static_cast<int>(errBuf.size()));
  if (n < 0) {
    errOut = errBuf.data();
  }
  return n;
}

void CgoTailscaleTransport::closeRead(int64_t connId)
{
  if (connId > 0) {
    ts_conn_close_read(connId);
  }
}

void CgoTailscaleTransport::closeWrite(int64_t connId)
{
  if (connId > 0) {
    ts_conn_close_write(connId);
  }
}

void CgoTailscaleTransport::closeConn(int64_t connId)
{
  if (connId > 0) {
    ts_conn_close(connId);
  }
}

} // namespace deskflow::tailscale
