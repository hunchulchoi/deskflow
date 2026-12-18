/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "tailscale/TailscaleNode.h"

namespace deskflow::tailscale {

TailscaleNode::TailscaleNode(std::shared_ptr<ITailscaleTransport> transport) : m_transport(std::move(transport))
{
}

TailscaleNode::~TailscaleNode()
{
  stop();
}

void TailscaleNode::setStatusObserver(StatusCallback cb)
{
  std::scoped_lock lock(m_mutex);
  m_observer = std::move(cb);
}

bool TailscaleNode::start(const std::string &hostname, const std::string &stateDir, std::string &errOut)
{
  if (!m_transport) {
    errOut = "tailscale transport is null";
    return false;
  }
  if (m_nodeId.load() > 0) {
    return true;
  }

  StatusCallback trampoline = [this](StatusKind kind, const std::string &detail) {
    StatusCallback copy;
    {
      std::scoped_lock lock(m_mutex);
      copy = m_observer;
    }
    if (copy) {
      copy(kind, detail);
    }
  };

  const int64_t id = m_transport->startNode(hostname, stateDir, std::move(trampoline), errOut);
  if (id <= 0) {
    return false;
  }
  m_nodeId.store(id);
  return true;
}

bool TailscaleNode::waitReady(int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut) const
{
  const int64_t id = m_nodeId.load();
  if (id <= 0 || !m_transport) {
    errOut = "tailscale node is not started";
    return false;
  }
  return m_transport->waitNodeReady(id, timeoutMs, infoOut, errOut);
}

void TailscaleNode::stop()
{
  const int64_t id = m_nodeId.exchange(-1);
  if (id > 0 && m_transport) {
    m_transport->stopNode(id);
  }
}

int64_t TailscaleNode::nodeId() const
{
  return m_nodeId.load();
}

bool TailscaleNode::isStarted() const
{
  return m_nodeId.load() > 0;
}

std::shared_ptr<ITailscaleTransport> TailscaleNode::transport() const
{
  return m_transport;
}

} // namespace deskflow::tailscale
