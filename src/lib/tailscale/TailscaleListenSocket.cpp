/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "tailscale/TailscaleListenSocket.h"

#include "base/Event.h"
#include "base/EventTypes.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "net/NetworkAddress.h"
#include "net/SocketException.h"
#include "tailscale/TailscaleDataSocket.h"

namespace deskflow::tailscale {

namespace {
constexpr int kReadyPollMs = 200;
}

TailscaleListenSocket::TailscaleListenSocket(IEventQueue *events, std::shared_ptr<TailscaleNode> node)
    : m_events(events),
      m_node(std::move(node))
{
}

TailscaleListenSocket::~TailscaleListenSocket()
{
  close();
}

void TailscaleListenSocket::bind(const NetworkAddress &addr)
{
  const int port = addr.getPort();
  if (port <= 0 || port > 65535) {
    throw SocketBindException("invalid Tailscale listen port");
  }
  if (!m_node || !m_node->transport()) {
    throw SocketBindException("Tailscale node is not initialized");
  }

  std::scoped_lock lock(m_mutex);
  if (m_acceptThread.joinable() || m_closing.load()) {
    return;
  }

  LOG_INFO("starting Tailscale listener on virtual port %d (0 host OS ports opened)", port);
  m_acceptThread = std::thread(&TailscaleListenSocket::acceptLoop, this, port);
}

void TailscaleListenSocket::acceptLoop(int port)
{
  while (!m_closing.load()) {
    if (!m_node->isStarted()) {
      LOG_ERR("Tailscale node stopped before listener became ready");
      return;
    }
    NodeReadyInfo info;
    std::string waitErr;
    if (m_node->waitReady(kReadyPollMs, info, waitErr)) {
      LOG_INFO("Tailscale node ready (%s / %s), opening tsnet listener on :%d", info.hostname.c_str(), info.ip.c_str(), port);
      break;
    }
    if (waitErr.find("stopped") != std::string::npos) {
      return;
    }
  }

  if (m_closing.load()) {
    return;
  }

  std::string err;
  const int64_t listenerId = m_node->transport()->listen(m_node->nodeId(), port, err);
  if (listenerId <= 0) {
    LOG_ERR("failed to open Tailscale tsnet listener on :%d: %s", port, err.c_str());
    return;
  }

  {
    std::scoped_lock lock(m_mutex);
    if (m_closing.load()) {
      m_node->transport()->closeListener(listenerId);
      return;
    }
    m_listenerId = listenerId;
  }

  while (!m_closing.load()) {
    std::string acceptErr;
    AcceptResult accepted = m_node->transport()->accept(listenerId, acceptErr);
    if (accepted.connId <= 0) {
      if (!m_closing.load()) {
        LOG_WARN("Tailscale accept stopped: %s", acceptErr.c_str());
      }
      break;
    }

    LOG_INFO("accepted Tailscale peer connection from %s", accepted.peerInfo.c_str());
    {
      std::scoped_lock lock(m_mutex);
      if (m_closing.load()) {
        m_node->transport()->closeConn(accepted.connId);
        break;
      }
      m_pending.push_back(std::move(accepted));
    }

    if (m_events != nullptr) {
      m_events->addEvent(Event(EventTypes::ListenSocketConnecting, getEventTarget()));
    }
  }
}

std::unique_ptr<IDataSocket> TailscaleListenSocket::accept()
{
  AcceptResult next;
  {
    std::scoped_lock lock(m_mutex);
    if (m_pending.empty()) {
      return nullptr;
    }
    next = std::move(m_pending.front());
    m_pending.pop_front();
  }
  return std::make_unique<TailscaleDataSocket>(m_events, m_node, next.connId, std::move(next.peerInfo));
}

void TailscaleListenSocket::close()
{
  m_closing.store(true);

  int64_t listenerId = -1;
  std::deque<AcceptResult> leftover;
  {
    std::scoped_lock lock(m_mutex);
    listenerId = m_listenerId;
    m_listenerId = -1;
    leftover.swap(m_pending);
  }

  if (m_node && m_node->transport()) {
    if (listenerId > 0) {
      m_node->transport()->closeListener(listenerId);
    }
    for (const auto &item : leftover) {
      m_node->transport()->closeConn(item.connId);
    }
  }

  if (m_acceptThread.joinable() && m_acceptThread.get_id() != std::this_thread::get_id()) {
    m_acceptThread.join();
  }
}

void *TailscaleListenSocket::getEventTarget() const
{
  return const_cast<void *>(static_cast<const void *>(this));
}

} // namespace deskflow::tailscale
