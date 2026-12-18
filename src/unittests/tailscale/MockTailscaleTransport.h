/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "tailscale/ITailscaleTransport.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace deskflow::tailscale::testing {

struct MockStreamPipe
{
  std::mutex mu;
  std::condition_variable cv;
  std::deque<char> data;
  bool writeClosed = false;
  bool readClosed = false;

  void push(const void *buf, int len)
  {
    const auto *bytes = static_cast<const char *>(buf);
    {
      std::scoped_lock lock(mu);
      if (readClosed) {
        return;
      }
      data.insert(data.end(), bytes, bytes + len);
    }
    cv.notify_all();
  }

  int pop(void *buf, int len, std::string &errOut)
  {
    std::unique_lock lock(mu);
    cv.wait(lock, [&] { return !data.empty() || writeClosed || readClosed; });
    if (!data.empty()) {
      const int toRead = std::min(len, static_cast<int>(data.size()));
      auto *out = static_cast<char *>(buf);
      for (int i = 0; i < toRead; ++i) {
        out[i] = data.front();
        data.pop_front();
      }
      return toRead;
    }
    if (readClosed) {
      errOut = "connection closed";
      return -1;
    }
    return 0; // EOF
  }

  void closeWrite()
  {
    {
      std::scoped_lock lock(mu);
      writeClosed = true;
    }
    cv.notify_all();
  }

  void closeRead()
  {
    {
      std::scoped_lock lock(mu);
      readClosed = true;
    }
    cv.notify_all();
  }
};

struct MockConnEndpoint
{
  std::shared_ptr<MockStreamPipe> inPipe;
  std::shared_ptr<MockStreamPipe> outPipe;
};

struct MockListenerState
{
  std::mutex mu;
  std::condition_variable cv;
  std::deque<AcceptResult> pending;
  bool closed = false;
};

class MockTailscaleTransport final : public ITailscaleTransport
{
public:
  bool autoReady = true;
  bool failDial = false;
  std::string dialError = "mock dial refused";
  std::string emitAuthUrlOnStart;
  std::string readyHostname = "deskflow-test.ts.net";
  std::string readyIp = "100.64.0.10";

  std::string lastDialHost;
  int lastDialPort = 0;
  int lastListenPort = 0;

  int64_t startNode(
      const std::string &hostname, const std::string &stateDir, StatusCallback cb, std::string &errOut
  ) override
  {
    if (hostname.empty() || stateDir.empty()) {
      errOut = "hostname and stateDir required";
      return -1;
    }
    const int64_t id = ++m_nextId;
    auto st = std::make_shared<NodeState>();
    st->cb = std::move(cb);
    {
      std::scoped_lock lock(m_mu);
      m_nodes[id] = st;
    }
    if (st->cb) {
      st->cb(StatusKind::Starting, hostname);
      if (!emitAuthUrlOnStart.empty()) {
        st->cb(StatusKind::AuthUrl, emitAuthUrlOnStart);
      }
    }
    if (autoReady) {
      markNodeReady(id, readyHostname, readyIp);
    }
    return id;
  }

  void markNodeReady(int64_t nodeId, const std::string &host, const std::string &ip)
  {
    std::shared_ptr<NodeState> st;
    {
      std::scoped_lock lock(m_mu);
      auto it = m_nodes.find(nodeId);
      if (it == m_nodes.end()) {
        return;
      }
      st = it->second;
    }
    {
      std::scoped_lock lock(st->mu);
      st->ready = true;
      st->info.hostname = host;
      st->info.ip = ip;
    }
    st->cv.notify_all();
    if (st->cb) {
      st->cb(StatusKind::Ready, host + "|" + ip);
    }
  }

  bool waitNodeReady(int64_t nodeId, int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut) override
  {
    std::shared_ptr<NodeState> st;
    {
      std::scoped_lock lock(m_mu);
      auto it = m_nodes.find(nodeId);
      if (it == m_nodes.end()) {
        errOut = "unknown node";
        return false;
      }
      st = it->second;
    }

    std::unique_lock lock(st->mu);
    auto pred = [&] { return st->ready || st->stopped; };
    if (timeoutMs > 0) {
      if (!st->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), pred)) {
        errOut = "timed out waiting for ready";
        return false;
      }
    } else {
      st->cv.wait(lock, pred);
    }
    if (st->stopped) {
      errOut = "node stopped";
      return false;
    }
    infoOut = st->info;
    return true;
  }

  void stopNode(int64_t nodeId) override
  {
    std::shared_ptr<NodeState> st;
    {
      std::scoped_lock lock(m_mu);
      auto it = m_nodes.find(nodeId);
      if (it == m_nodes.end()) {
        return;
      }
      st = it->second;
      m_nodes.erase(it);
    }
    {
      std::scoped_lock lock(st->mu);
      st->stopped = true;
    }
    st->cv.notify_all();
    if (st->cb) {
      st->cb(StatusKind::Stopped, "");
    }
  }

  int64_t listen(int64_t nodeId, int port, std::string &errOut) override
  {
    std::scoped_lock lock(m_mu);
    if (!m_nodes.contains(nodeId)) {
      errOut = "invalid node";
      return -1;
    }
    const int64_t id = ++m_nextId;
    lastListenPort = port;
    auto ln = std::make_shared<MockListenerState>();
    m_listeners[id] = ln;
    m_portToListener[port] = id;
    return id;
  }

  AcceptResult accept(int64_t listenerId, std::string &errOut) override
  {
    std::shared_ptr<MockListenerState> ln;
    {
      std::scoped_lock lock(m_mu);
      auto it = m_listeners.find(listenerId);
      if (it == m_listeners.end()) {
        errOut = "invalid listener";
        return {};
      }
      ln = it->second;
    }

    std::unique_lock lock(ln->mu);
    ln->cv.wait(lock, [&] { return !ln->pending.empty() || ln->closed; });
    if (!ln->pending.empty()) {
      auto res = ln->pending.front();
      ln->pending.pop_front();
      return res;
    }
    errOut = "listener closed";
    return {};
  }

  void closeListener(int64_t listenerId) override
  {
    std::shared_ptr<MockListenerState> ln;
    {
      std::scoped_lock lock(m_mu);
      auto it = m_listeners.find(listenerId);
      if (it == m_listeners.end()) {
        return;
      }
      ln = it->second;
      m_listeners.erase(it);
    }
    {
      std::scoped_lock lock(ln->mu);
      ln->closed = true;
    }
    ln->cv.notify_all();
  }

  int64_t dial(int64_t nodeId, const std::string &host, int port, int /*timeoutMs*/, std::string &errOut) override
  {
    std::shared_ptr<MockListenerState> ln;
    {
      std::scoped_lock lock(m_mu);
      lastDialHost = host;
      lastDialPort = port;
      if (!m_nodes.contains(nodeId)) {
        errOut = "invalid node";
        return -1;
      }
      if (failDial) {
        errOut = dialError;
        return -1;
      }
      auto portIt = m_portToListener.find(port);
      if (portIt != m_portToListener.end()) {
        auto lnIt = m_listeners.find(portIt->second);
        if (lnIt != m_listeners.end()) {
          ln = lnIt->second;
        }
      }
    }

    auto c2s = std::make_shared<MockStreamPipe>();
    auto s2c = std::make_shared<MockStreamPipe>();
    const int64_t clientConnId = ++m_nextId;
    const int64_t serverConnId = ++m_nextId;
    {
      std::scoped_lock lock(m_mu);
      m_conns[clientConnId] = std::make_shared<MockConnEndpoint>(MockConnEndpoint{s2c, c2s});
      m_conns[serverConnId] = std::make_shared<MockConnEndpoint>(MockConnEndpoint{c2s, s2c});
    }

    if (ln) {
      {
        std::scoped_lock lock(ln->mu);
        ln->pending.push_back(AcceptResult{serverConnId, "peer-node (user@example.com)"});
      }
      ln->cv.notify_one();
    }
    return clientConnId;
  }

  int64_t injectAcceptedPair(int port, int64_t &peerEndOut, const std::string &peerInfo = "mock-peer")
  {
    std::shared_ptr<MockListenerState> ln;
    {
      std::scoped_lock lock(m_mu);
      auto portIt = m_portToListener.find(port);
      if (portIt == m_portToListener.end()) {
        return -1;
      }
      auto lnIt = m_listeners.find(portIt->second);
      if (lnIt == m_listeners.end()) {
        return -1;
      }
      ln = lnIt->second;
    }

    auto p2s = std::make_shared<MockStreamPipe>();
    auto s2p = std::make_shared<MockStreamPipe>();
    const int64_t serverConnId = ++m_nextId;
    peerEndOut = ++m_nextId;
    {
      std::scoped_lock lock(m_mu);
      m_conns[serverConnId] = std::make_shared<MockConnEndpoint>(MockConnEndpoint{p2s, s2p});
      m_conns[peerEndOut] = std::make_shared<MockConnEndpoint>(MockConnEndpoint{s2p, p2s});
    }
    {
      std::scoped_lock lock(ln->mu);
      ln->pending.push_back(AcceptResult{serverConnId, peerInfo});
    }
    ln->cv.notify_one();
    return serverConnId;
  }

  int read(int64_t connId, void *buf, int len, std::string &errOut) override
  {
    auto ep = getConn(connId);
    if (!ep) {
      errOut = "invalid conn";
      return -1;
    }
    return ep->inPipe->pop(buf, len, errOut);
  }

  int write(int64_t connId, const void *buf, int len, std::string &errOut) override
  {
    auto ep = getConn(connId);
    if (!ep) {
      errOut = "invalid conn";
      return -1;
    }
    {
      std::scoped_lock lock(ep->outPipe->mu);
      if (ep->outPipe->writeClosed || ep->outPipe->readClosed) {
        errOut = "broken pipe";
        return -1;
      }
    }
    ep->outPipe->push(buf, len);
    return len;
  }

  void closeRead(int64_t connId) override
  {
    if (auto ep = getConn(connId)) {
      ep->inPipe->closeRead();
    }
  }

  void closeWrite(int64_t connId) override
  {
    if (auto ep = getConn(connId)) {
      ep->outPipe->closeWrite();
    }
  }

  void closeConn(int64_t connId) override
  {
    std::shared_ptr<MockConnEndpoint> ep;
    {
      std::scoped_lock lock(m_mu);
      auto it = m_conns.find(connId);
      if (it == m_conns.end()) {
        return;
      }
      ep = it->second;
      m_conns.erase(it);
    }
    ep->inPipe->closeRead();
    ep->outPipe->closeWrite();
  }

private:
  struct NodeState
  {
    std::mutex mu;
    std::condition_variable cv;
    bool ready = false;
    bool stopped = false;
    NodeReadyInfo info;
    StatusCallback cb;
  };

  std::shared_ptr<MockConnEndpoint> getConn(int64_t connId)
  {
    std::scoped_lock lock(m_mu);
    auto it = m_conns.find(connId);
    return it != m_conns.end() ? it->second : nullptr;
  }

  std::atomic<int64_t> m_nextId{0};
  std::mutex m_mu;
  std::unordered_map<int64_t, std::shared_ptr<NodeState>> m_nodes;
  std::unordered_map<int64_t, std::shared_ptr<MockListenerState>> m_listeners;
  std::unordered_map<int, int64_t> m_portToListener;
  std::unordered_map<int64_t, std::shared_ptr<MockConnEndpoint>> m_conns;
};

} // namespace deskflow::tailscale::testing
