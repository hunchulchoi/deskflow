/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "net/ISocketFactory.h"
#include "tailscale/TailscaleNode.h"

#include <memory>

class IEventQueue;

namespace deskflow::tailscale {

class TailscaleSocketFactory final : public ISocketFactory
{
public:
  TailscaleSocketFactory(IEventQueue *events, std::shared_ptr<TailscaleNode> node);
  ~TailscaleSocketFactory() override = default;

  IDataSocket *create(
      IArchNetwork::AddressFamily family = IArchNetwork::AddressFamily::INet,
      SecurityLevel securityLevel = SecurityLevel::PlainText
  ) const override;

  IListenSocket *createListen(
      IArchNetwork::AddressFamily family = IArchNetwork::AddressFamily::INet,
      SecurityLevel securityLevel = SecurityLevel::PlainText
  ) const override;

private:
  IEventQueue *m_events = nullptr;
  std::shared_ptr<TailscaleNode> m_node;
};

} // namespace deskflow::tailscale
