/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "TailscaleSocketTests.h"

#include "MockTailscaleTransport.h"
#include "base/Event.h"
#include "base/EventQueue.h"
#include "base/EventTypes.h"
#include "net/NetworkAddress.h"
#include "tailscale/TailscaleDataSocket.h"
#include "tailscale/TailscaleListenSocket.h"
#include "tailscale/TailscaleNode.h"
#include "tailscale/TailscaleSocketFactory.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

using namespace deskflow::tailscale;
using namespace deskflow::tailscale::testing;

namespace {

struct RecordedEvent
{
  EventTypes type = EventTypes::Unknown;
  void *target = nullptr;
  std::string failedReason;
};

class RecordingEventQueue final : public EventQueue
{
public:
  void addEvent(Event &&event) override
  {
    RecordedEvent rec;
    rec.type = event.getType();
    rec.target = event.getTarget();
    if (rec.type == EventTypes::DataSocketConnectionFailed && event.getData() != nullptr) {
      auto *info = static_cast<IDataSocket::ConnectionFailedInfo *>(event.getData());
      rec.failedReason = info->m_what;
      delete info;
    } else {
      Event::deleteData(event);
    }
    {
      std::scoped_lock lock(m_recMu);
      m_recorded.push_back(std::move(rec));
    }
    m_recCv.notify_all();
  }

  bool waitFor(EventTypes expectedType, void *expectedTarget, std::string *failedReasonOut = nullptr, int timeoutMs = 2000)
  {
    std::unique_lock lock(m_recMu);
    return m_recCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
      for (auto it = m_recorded.begin(); it != m_recorded.end(); ++it) {
        if (it->type == expectedType && (expectedTarget == nullptr || it->target == expectedTarget)) {
          if (failedReasonOut != nullptr) {
            *failedReasonOut = it->failedReason;
          }
          m_recorded.erase(it);
          return true;
        }
      }
      return false;
    });
  }

private:
  std::mutex m_recMu;
  std::condition_variable m_recCv;
  std::vector<RecordedEvent> m_recorded;
};

std::string readExact(IDataSocket *sock, size_t expectedLen, RecordingEventQueue &queue, int timeoutMs = 2000)
{
  std::string out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (out.size() < expectedLen && std::chrono::steady_clock::now() < deadline) {
    if (sock->getSize() > 0) {
      char buf[256];
      const uint32_t n = sock->read(buf, sizeof(buf));
      out.append(buf, n);
      continue;
    }
    queue.waitFor(EventTypes::StreamInputReady, sock->getEventTarget(), nullptr, 50);
  }
  return out;
}

} // namespace

void TailscaleSocketTests::initTestCase()
{
  m_arch.init();
}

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

void TailscaleSocketTests::listenAcceptAndClose()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  auto node = std::make_shared<TailscaleNode>(transport);
  std::string err;
  QVERIFY(node->start("deskflow-server", "/tmp/ts-listen", err));

  RecordingEventQueue events;
  TailscaleListenSocket listener(&events, node);
  NetworkAddress bindAddr(24800);
  listener.bind(bindAddr);

  // Wait until mock transport records the listen port
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (transport->lastListenPort != 24800 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  QCOMPARE(transport->lastListenPort, 24800);

  int64_t peerConn = -1;
  QVERIFY(transport->injectAcceptedPair(24800, peerConn, "laptop (alice@example.com)") > 0);

  QVERIFY(events.waitFor(EventTypes::ListenSocketConnecting, listener.getEventTarget()));
  auto accepted = listener.accept();
  QVERIFY(accepted != nullptr);

  accepted->close();
  transport->closeConn(peerConn);
  listener.close();
  node->stop();
}

void TailscaleSocketTests::dataSocketConnectSuccessAndBidirectionalStream()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  auto node = std::make_shared<TailscaleNode>(transport);
  std::string err;
  QVERIFY(node->start("deskflow-both", "/tmp/ts-stream", err));

  RecordingEventQueue events;
  TailscaleListenSocket listener(&events, node);
  listener.bind(NetworkAddress(24800));

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (transport->lastListenPort != 24800 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  QCOMPARE(transport->lastListenPort, 24800);

  TailscaleDataSocket client(&events, node);
  NetworkAddress serverAddr("deskflow-mac.tail123.ts.net", 24800);
  client.connect(serverAddr);

  QVERIFY(events.waitFor(EventTypes::DataSocketConnected, client.getEventTarget()));
  QCOMPARE(QString::fromStdString(transport->lastDialHost), QStringLiteral("deskflow-mac.tail123.ts.net"));
  QCOMPARE(transport->lastDialPort, 24800);

  std::unique_ptr<IDataSocket> serverSide;
  const auto acceptDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!serverSide && std::chrono::steady_clock::now() < acceptDeadline) {
    serverSide = listener.accept();
    if (!serverSide) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  QVERIFY(serverSide != nullptr);

  const std::string msg1 = "ping-from-client";
  client.write(msg1.data(), static_cast<uint32_t>(msg1.size()));
  client.flush();
  QCOMPARE(QString::fromStdString(readExact(serverSide.get(), msg1.size(), events)), QString::fromStdString(msg1));

  const std::string msg2 = "pong-from-server";
  serverSide->write(msg2.data(), static_cast<uint32_t>(msg2.size()));
  serverSide->flush();
  QCOMPARE(QString::fromStdString(readExact(&client, msg2.size(), events)), QString::fromStdString(msg2));

  client.close();
  serverSide->close();
  listener.close();
  node->stop();
}

void TailscaleSocketTests::dataSocketConnectFailureEmitsFailedEvent()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  transport->failDial = true;
  transport->dialError = "peer unreachable in tailnet";

  auto node = std::make_shared<TailscaleNode>(transport);
  std::string err;
  QVERIFY(node->start("deskflow-client", "/tmp/ts-fail", err));

  RecordingEventQueue events;
  TailscaleDataSocket client(&events, node);
  client.connect(NetworkAddress("missing-host", 24800));

  std::string failedMsg;
  QVERIFY(events.waitFor(EventTypes::DataSocketConnectionFailed, client.getEventTarget(), &failedMsg));
  QVERIFY(failedMsg.find("peer unreachable") != std::string::npos);

  client.close();
  node->stop();
}

void TailscaleSocketTests::dataSocketCloseWhileReadBlocked()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  auto node = std::make_shared<TailscaleNode>(transport);
  std::string err;
  QVERIFY(node->start("deskflow-close", "/tmp/ts-close", err));

  RecordingEventQueue events;
  TailscaleDataSocket client(&events, node);
  client.connect(NetworkAddress("deskflow-mac", 24800));
  QVERIFY(events.waitFor(EventTypes::DataSocketConnected, client.getEventTarget()));

  // Give read thread a moment to block in transport->read(), then close cleanly
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  client.close();
  node->stop();
}

void TailscaleSocketTests::socketFactoryCreatesTailscaleSockets()
{
  auto transport = std::make_shared<MockTailscaleTransport>();
  auto node = std::make_shared<TailscaleNode>(transport);
  std::string err;
  QVERIFY(node->start("deskflow-factory", "/tmp/ts-factory", err));

  EventQueue events;
  TailscaleSocketFactory factory(&events, node);

  std::unique_ptr<IDataSocket> dataSock(factory.create(IArchNetwork::AddressFamily::INet, SecurityLevel::PeerAuth));
  std::unique_ptr<IListenSocket> listenSock(
      factory.createListen(IArchNetwork::AddressFamily::INet, SecurityLevel::PeerAuth)
  );

  QVERIFY(dataSock != nullptr);
  QVERIFY(listenSock != nullptr);

  dataSock.reset();
  listenSock.reset();
  node->stop();
}

QTEST_MAIN(TailscaleSocketTests)
