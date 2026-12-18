/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "tailscale/TailscaleDataSocket.h"

#include "base/Event.h"
#include "base/EventTypes.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "io/IOException.h"
#include "net/NetworkAddress.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace deskflow::tailscale {

namespace {
constexpr int kReadChunkBytes = 16384;
constexpr int kWriteChunkBytes = 16384;
constexpr int kReadyPollMs = 200;
constexpr int kDialTimeoutMs = 15000;
} // namespace

TailscaleDataSocket::TailscaleDataSocket(IEventQueue *events, std::shared_ptr<TailscaleNode> node)
    : IDataSocket(events),
      m_events(events),
      m_node(std::move(node))
{
}

TailscaleDataSocket::TailscaleDataSocket(
    IEventQueue *events, std::shared_ptr<TailscaleNode> node, int64_t acceptedConnId, std::string peerInfo
)
    : IDataSocket(events),
      m_events(events),
      m_node(std::move(node)),
      m_peerInfo(std::move(peerInfo)),
      m_connId(acceptedConnId),
      m_readable(true),
      m_writable(true),
      m_connected(true)
{
  std::scoped_lock lock(m_mutex);
  startIoThreadsLocked();
}

TailscaleDataSocket::~TailscaleDataSocket()
{
  close();
}

void TailscaleDataSocket::bind(const NetworkAddress & /*addr*/)
{
  // Tailscale tsnet binds internally on the userspace WireGuard netstack; no OS interface bind needed.
}

void TailscaleDataSocket::connect(const NetworkAddress &addr)
{
  const std::string host = addr.getHostname();
  const int port = addr.getPort();
  if (host.empty() || port <= 0) {
    sendConnectionFailedEvent("invalid Tailscale server address or port");
    return;
  }

  std::scoped_lock lock(m_mutex);
  if (m_connected || m_connectThread.joinable() || m_closing.load()) {
    return;
  }
  m_connectThread = std::thread(&TailscaleDataSocket::connectLoop, this, host, port);
}

void TailscaleDataSocket::startIoThreadsLocked()
{
  if (m_ioStarted || m_closing.load()) {
    return;
  }
  m_ioStarted = true;
  m_readThread = std::thread(&TailscaleDataSocket::readLoop, this);
  m_writeThread = std::thread(&TailscaleDataSocket::writeLoop, this);
}

void TailscaleDataSocket::connectLoop(std::string host, int port)
{
  if (!m_node || !m_node->transport()) {
    sendConnectionFailedEvent("Tailscale node is not initialized");
    return;
  }

  // Wait for Tailscale node readiness in short intervals so close() can interrupt quickly.
  while (!m_closing.load()) {
    if (!m_node->isStarted()) {
      sendConnectionFailedEvent("Tailscale node is not started");
      return;
    }
    NodeReadyInfo info;
    std::string waitErr;
    if (m_node->waitReady(kReadyPollMs, info, waitErr)) {
      break;
    }
    if (m_closing.load()) {
      return;
    }
    if (waitErr.find("stopped") != std::string::npos) {
      sendConnectionFailedEvent(waitErr);
      return;
    }
  }

  if (m_closing.load()) {
    return;
  }

  std::string dialErr;
  const int64_t connId = m_node->transport()->dial(m_node->nodeId(), host, port, kDialTimeoutMs, dialErr);
  if (connId <= 0) {
    if (!m_closing.load()) {
      LOG_WARN("Tailscale dial to %s:%d failed: %s", host.c_str(), port, dialErr.c_str());
      sendConnectionFailedEvent(dialErr.empty() ? "Tailscale dial failed" : dialErr);
    }
    return;
  }

  {
    std::scoped_lock lock(m_mutex);
    if (m_closing.load()) {
      m_node->transport()->closeConn(connId);
      return;
    }
    m_connId = connId;
    m_connected = true;
    m_readable = true;
    m_writable = true;
    startIoThreadsLocked();
  }

  LOG_INFO("connected via Tailscale to %s:%d", host.c_str(), port);
  sendEvent(EventTypes::DataSocketConnected);
}

void TailscaleDataSocket::readLoop()
{
  std::vector<uint8_t> buf(kReadChunkBytes);

  while (!m_closing.load()) {
    int64_t connId = -1;
    {
      std::scoped_lock lock(m_mutex);
      if (!m_readable || m_connId <= 0) {
        break;
      }
      connId = m_connId;
    }

    std::string err;
    const int n = m_node->transport()->read(connId, buf.data(), static_cast<int>(buf.size()), err);
    if (n > 0) {
      bool wasEmpty = false;
      {
        std::scoped_lock lock(m_mutex);
        if (!m_readable || m_closing.load()) {
          break;
        }
        wasEmpty = (m_inputBuffer.getSize() == 0);
        m_inputBuffer.write(buf.data(), static_cast<uint32_t>(n));
      }
      if (wasEmpty) {
        sendEvent(EventTypes::StreamInputReady);
      }
      continue;
    }

    bool shouldSendDisconnected = false;
    bool shouldSendInputShutdown = false;
    {
      std::scoped_lock lock(m_mutex);
      if (m_readable) {
        m_readable = false;
        if (!m_closing.load()) {
          shouldSendInputShutdown = true;
          if (!m_writable) {
            shouldSendDisconnected = true;
          }
        }
      }
      if (n < 0 && !m_closing.load()) {
        LOG_DEBUG("Tailscale socket read ended: %s", err.c_str());
        m_fatal = true;
        shouldSendDisconnected = true;
      }
    }

    if (shouldSendInputShutdown) {
      sendEvent(EventTypes::StreamInputShutdown);
    }
    if (shouldSendDisconnected) {
      sendEvent(EventTypes::SocketDisconnected);
    }
    break;
  }
}

void TailscaleDataSocket::writeLoop()
{
  std::vector<uint8_t> chunk;

  while (true) {
    int64_t connId = -1;
    {
      std::unique_lock lock(m_mutex);
      m_writeCv.wait(lock, [&] {
        return m_closing.load() || !m_writable || m_outputBuffer.getSize() > 0;
      });

      if (m_closing.load() || !m_writable) {
        m_flushedCv.notify_all();
        break;
      }

      const uint32_t available = m_outputBuffer.getSize();
      if (available == 0) {
        continue;
      }

      const uint32_t toTake = std::min<uint32_t>(available, kWriteChunkBytes);
      chunk.resize(toTake);
      std::memcpy(chunk.data(), m_outputBuffer.peek(toTake), toTake);
      m_outputBuffer.pop(toTake);
      connId = m_connId;
    }

    size_t offset = 0;
    bool writeFailed = false;
    std::string err;
    while (offset < chunk.size() && !m_closing.load()) {
      const int written = m_node->transport()->write(
          connId, chunk.data() + offset, static_cast<int>(chunk.size() - offset), err
      );
      if (written <= 0) {
        writeFailed = true;
        break;
      }
      offset += static_cast<size_t>(written);
    }

    if (writeFailed) {
      bool notifyErr = false;
      {
        std::scoped_lock lock(m_mutex);
        m_writable = false;
        m_outputBuffer.pop(m_outputBuffer.getSize());
        m_flushedCv.notify_all();
        if (!m_closing.load()) {
          m_fatal = true;
          notifyErr = true;
        }
      }
      if (notifyErr) {
        LOG_DEBUG("Tailscale socket write failed: %s", err.c_str());
        sendEvent(EventTypes::StreamOutputError);
        sendEvent(EventTypes::SocketDisconnected);
      }
      break;
    }

    bool flushed = false;
    {
      std::scoped_lock lock(m_mutex);
      if (m_outputBuffer.getSize() == 0) {
        flushed = true;
        m_flushedCv.notify_all();
      }
    }
    if (flushed && !m_closing.load()) {
      sendEvent(EventTypes::StreamOutputFlushed);
    }
  }
}

uint32_t TailscaleDataSocket::read(void *buffer, uint32_t n)
{
  std::scoped_lock lock(m_mutex);
  const uint32_t available = m_inputBuffer.getSize();
  const uint32_t toRead = std::min(n, available);
  if (toRead > 0) {
    if (buffer != nullptr) {
      std::memcpy(buffer, m_inputBuffer.peek(toRead), toRead);
    }
    m_inputBuffer.pop(toRead);
  }
  return toRead;
}

void TailscaleDataSocket::write(const void *buffer, uint32_t n)
{
  if (n == 0) {
    return;
  }

  {
    std::scoped_lock lock(m_mutex);
    if (!m_writable || m_closing.load()) {
      throw IOClosedException();
    }
    m_outputBuffer.write(buffer, n);
  }
  m_writeCv.notify_one();
}

void TailscaleDataSocket::flush()
{
  std::unique_lock lock(m_mutex);
  m_flushedCv.wait(lock, [&] {
    return m_outputBuffer.getSize() == 0 || !m_writable || m_closing.load();
  });
}

void TailscaleDataSocket::shutdownInput()
{
  int64_t connId = -1;
  bool shouldNotify = false;
  {
    std::scoped_lock lock(m_mutex);
    if (m_readable) {
      m_readable = false;
      connId = m_connId;
      m_inputBuffer.pop(m_inputBuffer.getSize());
      shouldNotify = !m_closing.load();
    }
  }
  if (connId > 0 && m_node && m_node->transport()) {
    m_node->transport()->closeRead(connId);
  }
  if (shouldNotify) {
    sendEvent(EventTypes::StreamInputShutdown);
  }
}

void TailscaleDataSocket::shutdownOutput()
{
  int64_t connId = -1;
  bool shouldNotify = false;
  {
    std::scoped_lock lock(m_mutex);
    if (m_writable) {
      m_writable = false;
      connId = m_connId;
      m_outputBuffer.pop(m_outputBuffer.getSize());
      shouldNotify = !m_closing.load();
    }
  }
  m_writeCv.notify_all();
  m_flushedCv.notify_all();
  if (connId > 0 && m_node && m_node->transport()) {
    m_node->transport()->closeWrite(connId);
  }
  if (shouldNotify) {
    sendEvent(EventTypes::StreamOutputShutdown);
  }
}

bool TailscaleDataSocket::isReady() const
{
  std::scoped_lock lock(m_mutex);
  return m_inputBuffer.getSize() > 0;
}

bool TailscaleDataSocket::isFatal() const
{
  std::scoped_lock lock(m_mutex);
  return m_fatal;
}

uint32_t TailscaleDataSocket::getSize() const
{
  std::scoped_lock lock(m_mutex);
  return m_inputBuffer.getSize();
}

void TailscaleDataSocket::close()
{
  const bool alreadyClosing = m_closing.exchange(true);
  int64_t connId = -1;
  {
    std::scoped_lock lock(m_mutex);
    m_readable = false;
    m_writable = false;
    m_connected = false;
    connId = m_connId;
    m_connId = -1;
    m_inputBuffer.pop(m_inputBuffer.getSize());
    m_outputBuffer.pop(m_outputBuffer.getSize());
  }
  m_writeCv.notify_all();
  m_flushedCv.notify_all();

  if (connId > 0 && m_node && m_node->transport()) {
    m_node->transport()->closeConn(connId);
  }

  // Always join threads safely (never self-join)
  if (m_connectThread.joinable() && m_connectThread.get_id() != std::this_thread::get_id()) {
    m_connectThread.join();
  }
  if (m_readThread.joinable() && m_readThread.get_id() != std::this_thread::get_id()) {
    m_readThread.join();
  }
  if (m_writeThread.joinable() && m_writeThread.get_id() != std::this_thread::get_id()) {
    m_writeThread.join();
  }

  if (!alreadyClosing && m_events != nullptr) {
    m_events->removeHandlers(getEventTarget());
  }
}

void *TailscaleDataSocket::getEventTarget() const
{
  return const_cast<void *>(static_cast<const void *>(this));
}

void TailscaleDataSocket::sendEvent(EventTypes type)
{
  if (m_events != nullptr) {
    m_events->addEvent(Event(type, getEventTarget()));
  }
}

void TailscaleDataSocket::sendConnectionFailedEvent(const std::string &reason)
{
  if (m_events != nullptr) {
    auto *info = new ConnectionFailedInfo(reason.c_str());
    m_events->addEvent(
        Event(EventTypes::DataSocketConnectionFailed, getEventTarget(), info, Event::EventFlags::DontFreeData)
    );
  }
}

} // namespace deskflow::tailscale
