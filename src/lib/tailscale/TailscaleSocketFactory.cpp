/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "tailscale/TailscaleSocketFactory.h"

#include "tailscale/TailscaleDataSocket.h"
#include "tailscale/TailscaleListenSocket.h"

namespace deskflow::tailscale {

TailscaleSocketFactory::TailscaleSocketFactory(IEventQueue *events, std::shared_ptr<TailscaleNode> node)
    : m_events(events),
      m_node(std::move(node))
{
}

IDataSocket *TailscaleSocketFactory::create(
    IArchNetwork::AddressFamily /*family*/, SecurityLevel /*securityLevel*/
) const
{
  return new TailscaleDataSocket(m_events, m_node);
}

IListenSocket *TailscaleSocketFactory::createListen(
    IArchNetwork::AddressFamily /*family*/, SecurityLevel /*securityLevel*/
) const
{
  return new TailscaleListenSocket(m_events, m_node);
}

} // namespace deskflow::tailscale
