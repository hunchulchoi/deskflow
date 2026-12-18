/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "TailscaleSocketTests.h"

#include "MockTailscaleTransport.h"
#include "tailscale/TailscaleNode.h"

#include <thread>
#include <vector>

using namespace deskflow::tailscale;
using namespace deskflow::tailscale::testing;

void TailscaleSocketTests::nodeStartEmitsStatusAndBecomesReady()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  transport->emitAuthUrlOnStart = "https://login.tailscale.com/a/test123";
  transport->readyHostname = "deskflow-mac.tail123.ts.net";
  transport->readyIp = "100.64.1.2";

  std::vector<std::pair<StatusKind, std::string>> events;
  TailscaleNode node(transport);
  node.setStatusObserver([&](StatusKind kind, const std::string &detail) { events.emplace_back(kind, detail); });

  std::string err;
  QVERIFY(node.start("deskflow-mac", "/tmp/ts-test", err));
  QVERIFY(err.empty());
  QVERIFY(node.nodeId() > 0);

  NodeReadyInfo info;
  QVERIFY(node.waitReady(1000, info, err));
  QCOMPARE(QString::fromStdString(info.hostname), QStringLiteral("deskflow-mac.tail123.ts.net"));
  QCOMPARE(QString::fromStdString(info.ip), QStringLiteral("100.64.1.2"));

  bool sawAuthUrl = false;
  bool sawReady = false;
  for (const auto &[k, d] : events) {
    if (k == StatusKind::AuthUrl && d == "https://login.tailscale.com/a/test123") {
      sawAuthUrl = true;
    }
    if (k == StatusKind::Ready && d == "deskflow-mac.tail123.ts.net|100.64.1.2") {
      sawReady = true;
    }
  }
  QVERIFY(sawAuthUrl);
  QVERIFY(sawReady);

  node.stop();
}

void TailscaleSocketTests::nodeStopUnblocksWaitReady()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  transport->autoReady = false;

  TailscaleNode node(transport);
  std::string err;
  QVERIFY(node.start("deskflow-win", "/tmp/ts-test-2", err));

  bool waitResult = true;
  std::thread waiter([&] {
    NodeReadyInfo info;
    std::string waitErr;
    waitResult = node.waitReady(0, info, waitErr);
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  node.stop();
  waiter.join();

  QVERIFY(!waitResult);
}

QTEST_MAIN(TailscaleSocketTests)
