# Deskflow Tailscale (`tsnet`) 전용 전송 계층 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deskflow 서버와 클라이언트가 내장 `tailscale.com/tsnet` 유저스페이스 네트워킹만 사용하도록 전환하여 macOS·Windows·Linux 모든 플랫폼에서 호스트 OS TCP 리슨 포트 0개로 동작하게 만든다.

**Architecture:** `src/lib/tailscale/go/`에 Go `tsnet`을 감싼 정수 핸들 기반 C-ABI 공유 라이브러리(`libdeskflow_tsnet`)를 구축하고, `src/lib/tailscale/`에 `ITailscaleTransport` 인터페이스를 통해 `TailscaleNode`, `TailscaleListenSocket`, `TailscaleDataSocket`, `TailscaleSocketFactory`를 구현한다. `ServerApp`/`ClientApp`/`Client`/`ClientListener`에서 기존 TCP 소켓과 OS DNS 조회를 제거하고 `TailscaleSocketFactory`만 사용하도록 교체하며, `CoreIpc`를 통해 GUI(`CoreProcess`, `MainWindow`, `SettingsDialog`)에 Tailscale 로그인 Auth URL과 준비 상태를 전달한다.

**Tech Stack:** Go 1.27 (`tailscale.com/tsnet`, `cgo` `-buildmode=c-shared`), C++20, CMake 3.24+, Ninja, Qt6 (Core, Widgets, Network, Test)

---

## File Structure

### 신규 생성 파일
- `src/lib/tailscale/go/go.mod` — Go 모듈 정의 (`tailscale.com/tsnet` 의존성)
- `src/lib/tailscale/go/handles.go` — 스레드 안전 `int64` 핸들 테이블 및 스트림 헬퍼
- `src/lib/tailscale/go/node.go` — 호스트명 정규화, 상태 디렉토리 `0700` 보장, `tsnet.Server` 래퍼 및 IPN 상태 감시
- `src/lib/tailscale/go/bridge.go` — C-ABI `//export` 함수 모음
- `src/lib/tailscale/go/bridge_test.go` — Go 단위 테스트 (`go test -race`)
- `src/lib/tailscale/CMakeLists.txt` — Go `c-shared` 크로스 플랫폼 빌드 및 `deskflow_tailscale` 정적 C++ 라이브러리 타겟
- `src/lib/tailscale/ITailscaleTransport.h` — C++ 전송 추상화 인터페이스 (DIP / Mock 지점)
- `src/lib/tailscale/CgoTailscaleTransport.h` / `.cpp` — `libdeskflow_tsnet` C-ABI 래퍼
- `src/lib/tailscale/TailscaleNode.h` / `.cpp` — 노드 수명·상태 관리 및 콜백 브릿지
- `src/lib/tailscale/TailscaleListenSocket.h` / `.cpp` — `IListenSocket` 구현 (Accept 스레드)
- `src/lib/tailscale/TailscaleDataSocket.h` / `.cpp` — `IDataSocket` + `IStream` 구현 (Connect/Read/Write 스레드)
- `src/lib/tailscale/TailscaleSocketFactory.h` / `.cpp` — `ISocketFactory` 구현
- `src/unittests/tailscale/CMakeLists.txt` — Tailscale C++ 테스트 타겟 등록
- `src/unittests/tailscale/MockTailscaleTransport.h` — 인메모리 채널 기반 Mock `ITailscaleTransport`
- `src/unittests/tailscale/TailscaleSocketTests.h` / `.cpp` — Node/Listen/Data/Factory Qt Test

### 수정 파일
- `src/lib/CMakeLists.txt` — `add_subdirectory(tailscale)` 추가
- `src/unittests/CMakeLists.txt` — `add_subdirectory(tailscale)` 추가
- `src/lib/common/Settings.h` — `Settings::Tailscale::Hostname`, `Settings::Tailscale::StateDir` 추가
- `src/lib/deskflow/CMakeLists.txt` — `app` 타겟에 `deskflow_tailscale` 링크
- `src/apps/deskflow-core/CMakeLists.txt` — macOS 번들/실행 디렉토리에 `libdeskflow_tsnet` 복사 및 rpath 설정
- `src/lib/deskflow/App.h` — `TailscaleNode` 공유 포인터 보관 멤버 추가
- `src/lib/deskflow/ServerApp.cpp` — `TailscaleSocketFactory` 강제, OS DNS `resolve()` 및 `SocketMultiplexer` 제거, `PlainText`(WireGuard 단독) 강제
- `src/lib/deskflow/ClientApp.cpp` — `TailscaleSocketFactory` 강제, OS DNS `resolve()` 및 `SocketMultiplexer` 제거
- `src/lib/server/ClientListener.cpp` — `m_address.getAddress()` null 안전 처리
- `src/lib/client/Client.cpp` — `resolve()` / `bindNetworkInterface()` 제거, `SecurityLevel::PlainText` 강제
- `src/lib/gui/core/CoreProcess.h` / `.cpp` — `tailscaleAuthUrl`, `tailscaleReady`, `tailscaleError` IPC 수신 및 시그널 방출
- `src/lib/gui/MainWindow.h` / `.cpp` — Auth URL 로그인 다이얼로그, Ready 시 Tailscale 주소 라벨 표시, 에러 로그 처리
- `src/lib/gui/dialogs/SettingsDialog.ui` / `.cpp` — Tailscale 호스트명 입력 필드 추가, 인터페이스/TLS 컨트롤 Tailscale 전용 안내로 비활성화

---

### Task 1: Go `tsnet` 모듈 초기화 및 핵심 유틸/핸들 테이블 TDD 구현

**Files:**
- Create: `src/lib/tailscale/go/go.mod`
- Create: `src/lib/tailscale/go/bridge_test.go`
- Create: `src/lib/tailscale/go/handles.go`
- Create: `src/lib/tailscale/go/node.go`

- [ ] **Step 1: Go 모듈 초기화 (`go.mod`)**

Run:
```bash
mkdir -p src/lib/tailscale/go
cd src/lib/tailscale/go && go mod init deskflow/tsnet
```
Expected: `src/lib/tailscale/go/go.mod` created.

- [ ] **Step 2: 실패하는 Go 단위 테스트 먼저 작성 (`src/lib/tailscale/go/bridge_test.go`)**

```go
package main

import (
	"bytes"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"sync"
	"testing"
)

func TestNormalizeHostname(t *testing.T) {
	cases := []struct {
		in   string
		want string
	}{
		{"My MacBook Pro!", "my-macbook-pro"},
		{"  Deskflow_Win11  ", "deskflow-win11"},
		{"---already--clean---", "already-clean"},
		{"", "deskflow-node"},
		{"!!!", "deskflow-node"},
		{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
	}

	for _, tc := range cases {
		if got := normalizeHostname(tc.in); got != tc.want {
			t.Errorf("normalizeHostname(%q) = %q, want %q", tc.in, got, tc.want)
		}
	}
}

func TestEnsureStateDirCreates0700Dir(t *testing.T) {
	base := t.TempDir()
	target := filepath.Join(base, "nested", "tailscale-state")

	if err := ensureStateDir(target); err != nil {
		t.Fatalf("ensureStateDir(%q) returned error: %v", target, err)
	}

	info, err := os.Stat(target)
	if err != nil {
		t.Fatalf("stat failed: %v", err)
	}
	if !info.IsDir() {
		t.Fatalf("expected directory at %q", target)
	}
	if runtime.GOOS != "windows" {
		if perm := info.Mode().Perm(); perm != 0700 {
			t.Errorf("expected mode 0700, got %o", perm)
		}
	}
}

func TestHandleTableConcurrencyAndLifecycle(t *testing.T) {
	tbl := newHandleTable[string]()
	const n = 64

	ids := make([]int64, n)
	var wg sync.WaitGroup
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			ids[idx] = tbl.add("item")
		}(i)
	}
	wg.Wait()

	seen := make(map[int64]bool, n)
	for _, id := range ids {
		if id <= 0 {
			t.Fatalf("expected positive handle id, got %d", id)
		}
		if seen[id] {
			t.Fatalf("duplicate handle id %d", id)
		}
		seen[id] = true

		val, ok := tbl.get(id)
		if !ok || val != "item" {
			t.Fatalf("get(%d) = (%q, %v), want (\"item\", true)", id, val, ok)
		}
		removed, ok := tbl.remove(id)
		if !ok || removed != "item" {
			t.Fatalf("remove(%d) = (%q, %v), want (\"item\", true)", id, removed, ok)
		}
		if _, ok := tbl.get(id); ok {
			t.Fatalf("expected handle %d to be gone after remove", id)
		}
	}
}

func TestManagedConnReadWriteClose(t *testing.T) {
	c1, c2 := net.Pipe()
	defer c2.Close()

	mc := &managedConn{conn: c1}
	payload := []byte("hello-deskflow-tsnet")

	go func() {
		_, _ = c2.Write(payload)
		_ = c2.Close()
	}()

	buf := make([]byte, 64)
	n, err := mc.read(buf)
	if err != nil {
		t.Fatalf("read failed: %v", err)
	}
	if !bytes.Equal(buf[:n], payload) {
		t.Fatalf("read = %q, want %q", buf[:n], payload)
	}

	n, err = mc.read(buf)
	if err != io.EOF || n != 0 {
		t.Fatalf("expected (0, EOF), got (%d, %v)", n, err)
	}

	if err := mc.close(); err != nil {
		t.Fatalf("close failed: %v", err)
	}
}
```

- [ ] **Step 3: 테스트 실행하여 컴파일/실패 확인 (RED)**

Run:
```bash
cd src/lib/tailscale/go && go test -v ./...
```
Expected: FAIL with undefined `normalizeHostname`, `ensureStateDir`, `newHandleTable`, `managedConn`.

- [ ] **Step 4: `src/lib/tailscale/go/handles.go` 작성**

```go
package main

import (
	"net"
	"sync"
	"sync/atomic"
)

type handleTable[T any] struct {
	mu     sync.RWMutex
	nextID atomic.Int64
	items  map[int64]T
}

func newHandleTable[T any]() *handleTable[T] {
	return &handleTable[T]{
		items: make(map[int64]T),
	}
}

func (t *handleTable[T]) add(v T) int64 {
	id := t.nextID.Add(1)
	t.mu.Lock()
	t.items[id] = v
	t.mu.Unlock()
	return id
}

func (t *handleTable[T]) get(id int64) (T, bool) {
	t.mu.RLock()
	v, ok := t.items[id]
	t.mu.RUnlock()
	return v, ok
}

func (t *handleTable[T]) remove(id int64) (T, bool) {
	t.mu.Lock()
	v, ok := t.items[id]
	if ok {
		delete(t.items, id)
	}
	t.mu.Unlock()
	return v, ok
}

type managedConn struct {
	conn net.Conn
}

func (m *managedConn) read(buf []byte) (int, error) {
	return m.conn.Read(buf)
}

func (m *managedConn) write(buf []byte) (int, error) {
	return m.conn.Write(buf)
}

func (m *managedConn) closeRead() error {
	if cr, ok := m.conn.(interface{ CloseRead() error }); ok {
		return cr.CloseRead()
	}
	return nil
}

func (m *managedConn) closeWrite() error {
	if cw, ok := m.conn.(interface{ CloseWrite() error }); ok {
		return cw.CloseWrite()
	}
	return nil
}

func (m *managedConn) close() error {
	return m.conn.Close()
}
```

- [ ] **Step 5: `tailscale.com/tsnet` 의존성 추가 및 `src/lib/tailscale/go/node.go` 작성**

Run:
```bash
cd src/lib/tailscale/go && go get tailscale.com/tsnet@latest
```

Create `src/lib/tailscale/go/node.go`:
```go
package main

import (
	"context"
	"errors"
	"fmt"
	"net"
	"os"
	"runtime"
	"strings"
	"sync"
	"time"

	"tailscale.com/ipn"
	"tailscale.com/tsnet"
)

const (
	statusStarting = 1
	statusAuthURL  = 2
	statusReady    = 3
	statusError    = 4
	statusStopped  = 5
)

type statusSink func(kind int, detail string)

func normalizeHostname(raw string) string {
	s := strings.ToLower(strings.TrimSpace(raw))
	var b strings.Builder
	b.Grow(len(s))
	lastDash := false
	for _, r := range s {
		if (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') {
			b.WriteRune(r)
			lastDash = false
		} else if !lastDash && b.Len() > 0 {
			b.WriteByte('-')
			lastDash = true
		}
	}
	res := strings.Trim(b.String(), "-")
	if len(res) > 63 {
		res = strings.TrimRight(res[:63], "-")
	}
	if res == "" {
		return "deskflow-node"
	}
	return res
}

func ensureStateDir(dir string) error {
	if strings.TrimSpace(dir) == "" {
		return errors.New("state directory must not be empty")
	}
	if err := os.MkdirAll(dir, 0700); err != nil {
		return err
	}
	if runtime.GOOS != "windows" {
		if err := os.Chmod(dir, 0700); err != nil {
			return err
		}
	}
	return nil
}

type managedNode struct {
	srv      *tsnet.Server
	ctx      context.Context
	cancel   context.CancelFunc
	readyCh  chan struct{}
	readyMu  sync.RWMutex
	ready    bool
	hostname string
	ip       string
	lastErr  error
	sink     statusSink
	closeOne sync.Once
}

type managedListener struct {
	node     *managedNode
	listener net.Listener
}

func startManagedNode(hostname, stateDir string, sink statusSink) (*managedNode, error) {
	if err := ensureStateDir(stateDir); err != nil {
		return nil, fmt.Errorf("failed to prepare state dir: %w", err)
	}

	normHost := normalizeHostname(hostname)
	srv := &tsnet.Server{
		Hostname: normHost,
		Dir:      stateDir,
		AuthKey:  os.Getenv("TS_AUTHKEY"),
		Logf:     func(string, ...any) {}, // Keep stderr/auth tokens quiet; status flows via callbacks
	}

	if err := srv.Start(); err != nil {
		return nil, fmt.Errorf("tsnet start failed: %w", err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	mn := &managedNode{
		srv:      srv,
		ctx:      ctx,
		cancel:   cancel,
		readyCh:  make(chan struct{}),
		hostname: normHost,
		sink:     sink,
	}

	if sink != nil {
		sink(statusStarting, normHost)
	}

	go mn.watchIPN()
	return mn, nil
}

func (m *managedNode) watchIPN() {
	lc, err := m.srv.LocalClient()
	if err != nil {
		m.fail(fmt.Errorf("local client error: %w", err))
		return
	}

	watcher, err := lc.WatchIPNBus(m.ctx, ipn.NotifyInitialState)
	if err != nil {
		if m.ctx.Err() == nil {
			m.fail(fmt.Errorf("watch IPN bus error: %w", err))
		}
		return
	}
	defer watcher.Close()

	var lastAuthURL string
	for {
		n, err := watcher.Next()
		if err != nil {
			if m.ctx.Err() == nil {
				m.fail(fmt.Errorf("IPN bus ended: %w", err))
			}
			return
		}
		if n.BrowseToURL != nil && *n.BrowseToURL != "" && *n.BrowseToURL != lastAuthURL {
			lastAuthURL = *n.BrowseToURL
			if m.sink != nil {
				m.sink(statusAuthURL, lastAuthURL)
			}
		}
		if n.State != nil && *n.State == ipn.Running {
			st, stErr := lc.Status(m.ctx)
			host := m.hostname
			ipStr := ""
			if stErr == nil && st != nil {
				if st.Self != nil && st.Self.DNSName != "" {
					host = strings.TrimSuffix(st.Self.DNSName, ".")
				}
				if len(st.TailscaleIPs) > 0 {
					ipStr = st.TailscaleIPs[0].String()
				}
			}
			m.markReady(host, ipStr)
		}
	}
}

func (m *managedNode) markReady(host, ip string) {
	m.readyMu.Lock()
	already := m.ready
	m.hostname = host
	m.ip = ip
	m.ready = true
	m.readyMu.Unlock()

	if !already {
		close(m.readyCh)
	}
	if m.sink != nil {
		m.sink(statusReady, host+"|"+ip)
	}
}

func (m *managedNode) fail(err error) {
	m.readyMu.Lock()
	m.lastErr = err
	m.readyMu.Unlock()
	if m.sink != nil {
		m.sink(statusError, err.Error())
	}
}

func (m *managedNode) waitReady(timeout time.Duration) (string, string, error) {
	var timerCh <-chan time.Time
	if timeout > 0 {
		t := time.NewTimer(timeout)
		defer t.Stop()
		timerCh = t.C
	}

	select {
	case <-m.readyCh:
		m.readyMu.RLock()
		defer m.readyMu.RUnlock()
		return m.hostname, m.ip, nil
	case <-m.ctx.Done():
		return "", "", errors.New("tailscale node stopped")
	case <-timerCh:
		return "", "", errors.New("timed out waiting for tailscale node ready")
	}
}

func (m *managedNode) peerInfo(remoteAddr string) string {
	lc, err := m.srv.LocalClient()
	if err != nil {
		return remoteAddr
	}
	ctx, cancel := context.WithTimeout(m.ctx, 2*time.Second)
	defer cancel()
	who, err := lc.WhoIs(ctx, remoteAddr)
	if err != nil || who == nil {
		return remoteAddr
	}
	nodeName := ""
	if who.Node != nil {
		nodeName = strings.TrimSuffix(who.Node.Name, ".")
	}
	loginName := ""
	if who.UserProfile != nil {
		loginName = who.UserProfile.LoginName
	}
	if nodeName != "" && loginName != "" {
		return fmt.Sprintf("%s (%s)", nodeName, loginName)
	}
	if nodeName != "" {
		return nodeName
	}
	return remoteAddr
}

func (m *managedNode) stop() error {
	var err error
	m.closeOne.Do(func() {
		m.cancel()
		err = m.srv.Close()
		if m.sink != nil {
			m.sink(statusStopped, "")
		}
	})
	return err
}
```

- [ ] **Step 6: Go 단위 테스트 실행 및 통과 확인 (GREEN)**

Run:
```bash
cd src/lib/tailscale/go && go test -race -v ./...
```
Expected: All 4 tests (`TestNormalizeHostname`, `TestEnsureStateDirCreates0700Dir`, `TestHandleTableConcurrencyAndLifecycle`, `TestManagedConnReadWriteClose`) PASS with `-race`.

- [ ] **Step 7: 커밋**

```bash
git add src/lib/tailscale/go/go.mod src/lib/tailscale/go/go.sum src/lib/tailscale/go/handles.go src/lib/tailscale/go/node.go src/lib/tailscale/go/bridge_test.go
git commit -m "feat(tailscale): add Go tsnet handle table, node lifecycle, and unit tests"
```

---

### Task 2: Go C-ABI 브릿지 (`bridge.go`) 구현 및 `c-shared` 빌드 검증

**Files:**
- Create: `src/lib/tailscale/go/bridge.go`
- Modify: `src/lib/tailscale/go/bridge_test.go`

- [ ] **Step 1: C-ABI 에러 버퍼 복사 및 핸들 에러 처리 테스트 추가 (`bridge_test.go`)**

Append to `src/lib/tailscale/go/bridge_test.go`:
```go
func TestInvalidHandleErrors(t *testing.T) {
	if _, ok := nodes.get(999999); ok {
		t.Fatal("expected unknown node handle to be missing")
	}
	if _, ok := listeners.get(999999); ok {
		t.Fatal("expected unknown listener handle to be missing")
	}
	if _, ok := conns.get(999999); ok {
		t.Fatal("expected unknown conn handle to be missing")
	}
}
```

- [ ] **Step 2: `src/lib/tailscale/go/bridge.go` 작성**

```go
package main

/*
#include <stdint.h>
#include <stdlib.h>

typedef void (*ts_status_callback_t)(int kind, const char *detail, void *user_data);

static inline void invoke_ts_status_cb(ts_status_callback_t cb, int kind, const char *detail, void *user_data) {
  if (cb != NULL) {
    cb(kind, detail, user_data);
  }
}
*/
import "C"

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"strconv"
	"time"
	"unsafe"
)

var (
	nodes     = newHandleTable[*managedNode]()
	listeners = newHandleTable[*managedListener]()
	conns     = newHandleTable[*managedConn]()
)

func writeCString(dst *C.char, dstLen C.int, s string) {
	if dst == nil || dstLen <= 0 {
		return
	}
	maxCopy := int(dstLen) - 1
	if len(s) > maxCopy {
		s = s[:maxCopy]
	}
	out := unsafe.Slice((*byte)(unsafe.Pointer(dst)), int(dstLen))
	copy(out, s)
	out[len(s)] = 0
}

//export ts_node_start
func ts_node_start(
	hostname *C.char,
	stateDir *C.char,
	cb C.ts_status_callback_t,
	userData unsafe.Pointer,
	errBuf *C.char,
	errBufLen C.int,
) C.int64_t {
	sink := statusSink(nil)
	if cb != nil {
		sink = func(kind int, detail string) {
			cDetail := C.CString(detail)
			defer C.free(unsafe.Pointer(cDetail))
			C.invoke_ts_status_cb(cb, C.int(kind), cDetail, userData)
		}
	}

	mn, err := startManagedNode(C.GoString(hostname), C.GoString(stateDir), sink)
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	return C.int64_t(nodes.add(mn))
}

//export ts_node_wait_ready
func ts_node_wait_ready(
	nodeID C.int64_t,
	timeoutMs C.int,
	hostBuf *C.char,
	hostBufLen C.int,
	ipBuf *C.char,
	ipBufLen C.int,
	errBuf *C.char,
	errBufLen C.int,
) C.int {
	mn, ok := nodes.get(int64(nodeID))
	if !ok {
		writeCString(errBuf, errBufLen, "invalid tailscale node handle")
		return -1
	}
	host, ip, err := mn.waitReady(time.Duration(timeoutMs) * time.Millisecond)
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	writeCString(hostBuf, hostBufLen, host)
	writeCString(ipBuf, ipBufLen, ip)
	return 0
}

//export ts_node_stop
func ts_node_stop(nodeID C.int64_t) C.int {
	mn, ok := nodes.remove(int64(nodeID))
	if !ok {
		return -1
	}
	if err := mn.stop(); err != nil {
		return -1
	}
	return 0
}

//export ts_listen
func ts_listen(nodeID C.int64_t, port C.int, errBuf *C.char, errBufLen C.int) C.int64_t {
	mn, ok := nodes.get(int64(nodeID))
	if !ok {
		writeCString(errBuf, errBufLen, "invalid tailscale node handle")
		return -1
	}
	if port <= 0 || port > 65535 {
		writeCString(errBuf, errBufLen, fmt.Sprintf("invalid port: %d", int(port)))
		return -1
	}
	ln, err := mn.srv.Listen("tcp", fmt.Sprintf(":%d", int(port)))
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	return C.int64_t(listeners.add(&managedListener{node: mn, listener: ln}))
}

//export ts_accept
func ts_accept(
	listenerID C.int64_t,
	peerBuf *C.char,
	peerBufLen C.int,
	errBuf *C.char,
	errBufLen C.int,
) C.int64_t {
	ml, ok := listeners.get(int64(listenerID))
	if !ok {
		writeCString(errBuf, errBufLen, "invalid tailscale listener handle")
		return -1
	}
	c, err := ml.listener.Accept()
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	if peerBuf != nil && peerBufLen > 0 && c.RemoteAddr() != nil {
		writeCString(peerBuf, peerBufLen, ml.node.peerInfo(c.RemoteAddr().String()))
	}
	return C.int64_t(conns.add(&managedConn{conn: c}))
}

//export ts_listener_close
func ts_listener_close(listenerID C.int64_t) C.int {
	ml, ok := listeners.remove(int64(listenerID))
	if !ok {
		return -1
	}
	if err := ml.listener.Close(); err != nil {
		return -1
	}
	return 0
}

//export ts_dial
func ts_dial(
	nodeID C.int64_t,
	host *C.char,
	port C.int,
	timeoutMs C.int,
	errBuf *C.char,
	errBufLen C.int,
) C.int64_t {
	mn, ok := nodes.get(int64(nodeID))
	if !ok {
		writeCString(errBuf, errBufLen, "invalid tailscale node handle")
		return -1
	}
	h := C.GoString(host)
	if h == "" || port <= 0 || port > 65535 {
		writeCString(errBuf, errBufLen, "invalid tailscale dial target")
		return -1
	}

	ctx := mn.ctx
	var cancel context.CancelFunc
	if timeoutMs > 0 {
		ctx, cancel = context.WithTimeout(mn.ctx, time.Duration(timeoutMs)*time.Millisecond)
		defer cancel()
	}

	addr := net.JoinHostPort(h, strconv.Itoa(int(port)))
	c, err := mn.srv.Dial(ctx, "tcp", addr)
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	return C.int64_t(conns.add(&managedConn{conn: c}))
}

//export ts_conn_read
func ts_conn_read(
	connID C.int64_t,
	buf unsafe.Pointer,
	length C.int,
	errBuf *C.char,
	errBufLen C.int,
) C.int {
	mc, ok := conns.get(int64(connID))
	if !ok {
		writeCString(errBuf, errBufLen, "invalid tailscale connection handle")
		return -1
	}
	if buf == nil || length <= 0 {
		return 0
	}
	slice := unsafe.Slice((*byte)(buf), int(length))
	n, err := mc.read(slice)
	if n > 0 {
		return C.int(n)
	}
	if errors.Is(err, io.EOF) {
		return 0
	}
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	return 0
}

//export ts_conn_write
func ts_conn_write(
	connID C.int64_t,
	buf unsafe.Pointer,
	length C.int,
	errBuf *C.char,
	errBufLen C.int,
) C.int {
	mc, ok := conns.get(int64(connID))
	if !ok {
		writeCString(errBuf, errBufLen, "invalid tailscale connection handle")
		return -1
	}
	if buf == nil || length <= 0 {
		return 0
	}
	slice := unsafe.Slice((*byte)(buf), int(length))
	n, err := mc.write(slice)
	if err != nil {
		writeCString(errBuf, errBufLen, err.Error())
		return -1
	}
	return C.int(n)
}

//export ts_conn_close_read
func ts_conn_close_read(connID C.int64_t) C.int {
	mc, ok := conns.get(int64(connID))
	if !ok {
		return -1
	}
	if err := mc.closeRead(); err != nil {
		return -1
	}
	return 0
}

//export ts_conn_close_write
func ts_conn_close_write(connID C.int64_t) C.int {
	mc, ok := conns.get(int64(connID))
	if !ok {
		return -1
	}
	if err := mc.closeWrite(); err != nil {
		return -1
	}
	return 0
}

//export ts_conn_close
func ts_conn_close(connID C.int64_t) C.int {
	mc, ok := conns.remove(int64(connID))
	if !ok {
		return -1
	}
	if err := mc.close(); err != nil {
		return -1
	}
	return 0
}

func main() {}
```

- [ ] **Step 3: Go 테스트 및 `c-shared` 빌드 검증**

Run:
```bash
cd src/lib/tailscale/go && go test -race -v ./... && CGO_ENABLED=1 go build -buildmode=c-shared -o /tmp/libdeskflow_tsnet_check.dylib . && rm -f /tmp/libdeskflow_tsnet_check.dylib /tmp/libdeskflow_tsnet_check.h
```
Expected: All Go tests PASS and `.dylib` + `.h` build cleanly with zero errors.

- [ ] **Step 4: 커밋**

```bash
git add src/lib/tailscale/go/bridge.go src/lib/tailscale/go/bridge_test.go
git commit -m "feat(tailscale): add Go C-ABI c-shared bridge for tsnet"
```

---

### Task 3: `ITailscaleTransport`, `CgoTailscaleTransport` 및 CMake 크로스 플랫폼 빌드 통합

**Files:**
- Create: `src/lib/tailscale/ITailscaleTransport.h`
- Create: `src/lib/tailscale/CgoTailscaleTransport.h`
- Create: `src/lib/tailscale/CgoTailscaleTransport.cpp`
- Create: `src/lib/tailscale/CMakeLists.txt`
- Modify: `src/lib/CMakeLists.txt`

- [ ] **Step 1: `src/lib/tailscale/ITailscaleTransport.h` 작성**

```cpp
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
```

- [ ] **Step 2: `src/lib/tailscale/CgoTailscaleTransport.h` 및 `.cpp` 작성**

`src/lib/tailscale/CgoTailscaleTransport.h`:
```cpp
/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "tailscale/ITailscaleTransport.h"

#include <memory>
#include <mutex>
#include <unordered_map>

namespace deskflow::tailscale {

class CgoTailscaleTransport final : public ITailscaleTransport
{
public:
  CgoTailscaleTransport() = default;
  ~CgoTailscaleTransport() override = default;

  int64_t startNode(
      const std::string &hostname, const std::string &stateDir, StatusCallback cb, std::string &errOut
  ) override;
  bool waitNodeReady(int64_t nodeId, int timeoutMs, NodeReadyInfo &infoOut, std::string &errOut) override;
  void stopNode(int64_t nodeId) override;

  int64_t listen(int64_t nodeId, int port, std::string &errOut) override;
  AcceptResult accept(int64_t listenerId, std::string &errOut) override;
  void closeListener(int64_t listenerId) override;

  int64_t dial(int64_t nodeId, const std::string &host, int port, int timeoutMs, std::string &errOut) override;

  int read(int64_t connId, void *buf, int len, std::string &errOut) override;
  int write(int64_t connId, const void *buf, int len, std::string &errOut) override;
  void closeRead(int64_t connId) override;
  void closeWrite(int64_t connId) override;
  void closeConn(int64_t connId) override;

private:
  struct CallbackBox
  {
    StatusCallback cb;
  };

  static void statusTrampoline(int kind, const char *detail, void *userData);

  std::mutex m_cbMutex;
  std::unordered_map<int64_t, std::unique_ptr<CallbackBox>> m_callbacks;
};

} // namespace deskflow::tailscale
```

`src/lib/tailscale/CgoTailscaleTransport.cpp`:
```cpp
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
```

- [ ] **Step 3: `src/lib/tailscale/CMakeLists.txt` 작성 및 `src/lib/CMakeLists.txt`에 등록**

Create `src/lib/tailscale/CMakeLists.txt`:
```cmake
# SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
# SPDX-License-Identifier: MIT

find_program(GO_EXECUTABLE go REQUIRED)

set(TSNET_GO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/go")
set(TSNET_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/tsnet_out")
file(MAKE_DIRECTORY "${TSNET_OUT_DIR}")

if(APPLE)
  set(TSNET_LIB_NAME "libdeskflow_tsnet.dylib")
elseif(WIN32)
  set(TSNET_LIB_NAME "deskflow_tsnet.dll")
else()
  set(TSNET_LIB_NAME "libdeskflow_tsnet.so")
endif()

set(TSNET_LIB_PATH "${TSNET_OUT_DIR}/${TSNET_LIB_NAME}")
set(TSNET_HEADER_PATH "${TSNET_OUT_DIR}/libdeskflow_tsnet.h")

set(TSNET_GO_SOURCES
  "${TSNET_GO_DIR}/go.mod"
  "${TSNET_GO_DIR}/go.sum"
  "${TSNET_GO_DIR}/handles.go"
  "${TSNET_GO_DIR}/node.go"
  "${TSNET_GO_DIR}/bridge.go"
)

if(APPLE)
  add_custom_command(
    OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}"
    COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
    COMMAND install_name_tool -id "@rpath/${TSNET_LIB_NAME}" "${TSNET_LIB_PATH}"
    WORKING_DIRECTORY "${TSNET_GO_DIR}"
    DEPENDS ${TSNET_GO_SOURCES}
    COMMENT "Building Go tsnet c-shared library (${TSNET_LIB_NAME})"
  )
elseif(WIN32)
  set(TSNET_DEF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/go/deskflow_tsnet.def")
  set(TSNET_IMPLIB_PATH "${TSNET_OUT_DIR}/deskflow_tsnet.lib")
  if(MSVC)
    find_program(MSVC_LIB_TOOL lib REQUIRED)
    add_custom_command(
      OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}" "${TSNET_IMPLIB_PATH}"
      COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TSNET_OUT_DIR}/deskflow_tsnet.h" "${TSNET_HEADER_PATH}"
      COMMAND ${MSVC_LIB_TOOL} /nologo /def:"${TSNET_DEF_PATH}" /out:"${TSNET_IMPLIB_PATH}" /machine:${BUILD_ARCHITECTURE}
      WORKING_DIRECTORY "${TSNET_GO_DIR}"
      DEPENDS ${TSNET_GO_SOURCES} "${TSNET_DEF_PATH}"
      COMMENT "Building Go tsnet c-shared DLL and MSVC import lib (${TSNET_LIB_NAME})"
    )
  else()
    add_custom_command(
      OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}"
      COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TSNET_OUT_DIR}/deskflow_tsnet.h" "${TSNET_HEADER_PATH}"
      WORKING_DIRECTORY "${TSNET_GO_DIR}"
      DEPENDS ${TSNET_GO_SOURCES}
      COMMENT "Building Go tsnet c-shared DLL (${TSNET_LIB_NAME})"
    )
  endif()
else()
  add_custom_command(
    OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}"
    COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
    WORKING_DIRECTORY "${TSNET_GO_DIR}"
    DEPENDS ${TSNET_GO_SOURCES}
    COMMENT "Building Go tsnet c-shared library (${TSNET_LIB_NAME})"
  )
endif()

add_custom_target(deskflow_tsnet_go DEPENDS "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}")

add_library(deskflow_tsnet_shared SHARED IMPORTED GLOBAL)
add_dependencies(deskflow_tsnet_shared deskflow_tsnet_go)
set_target_properties(deskflow_tsnet_shared PROPERTIES
  IMPORTED_LOCATION "${TSNET_LIB_PATH}"
)
if(WIN32 AND EXISTS "${TSNET_IMPLIB_PATH}")
  set_target_properties(deskflow_tsnet_shared PROPERTIES
    IMPORTED_IMPLIB "${TSNET_IMPLIB_PATH}"
  )
endif()

# Pure C++ socket/node logic (linkable without Go runtime in unit tests)
add_library(deskflow_tailscale_core STATIC
  ITailscaleTransport.h
  TailscaleNode.h
  TailscaleNode.cpp
  TailscaleListenSocket.h
  TailscaleListenSocket.cpp
  TailscaleDataSocket.h
  TailscaleDataSocket.cpp
  TailscaleSocketFactory.h
  TailscaleSocketFactory.cpp
)

target_link_libraries(deskflow_tailscale_core
  PUBLIC
    net
    base
    io
    mt
    common
)

# Full Tailscale library including CGO bridge
add_library(deskflow_tailscale STATIC
  CgoTailscaleTransport.h
  CgoTailscaleTransport.cpp
)

add_dependencies(deskflow_tailscale deskflow_tsnet_go)
target_include_directories(deskflow_tailscale PRIVATE "${TSNET_OUT_DIR}")
target_link_libraries(deskflow_tailscale
  PUBLIC
    deskflow_tailscale_core
    deskflow_tsnet_shared
)

set(DESKFLOW_TSNET_LIB_PATH "${TSNET_LIB_PATH}" PARENT_SCOPE)
set(DESKFLOW_TSNET_LIB_NAME "${TSNET_LIB_NAME}" PARENT_SCOPE)
```

Note: `deskflow_tailscale_core` separates pure C++ socket/node logic from `CgoTailscaleTransport` so C++ unit tests link cleanly without Go runtime initialization overhead!

Modify `src/lib/CMakeLists.txt` to add `add_subdirectory(tailscale)` after `add_subdirectory(net)`.

- [ ] **Step 4: 커밋 (Task 4~5 소스 파일 작성 후 함께 빌드 검증 예정이므로 여기선 인터페이스/브릿지 먼저 커밋)**

```bash
git add src/lib/tailscale/ITailscaleTransport.h src/lib/tailscale/CgoTailscaleTransport.h src/lib/tailscale/CgoTailscaleTransport.cpp src/lib/tailscale/CMakeLists.txt
git commit -m "feat(tailscale): add ITailscaleTransport, CGO bridge, and CMake build rules"
```

---

### Task 4: `TailscaleNode` 수명·상태 관리 TDD 구현

**Files:**
- Create: `src/unittests/tailscale/MockTailscaleTransport.h`
- Create: `src/unittests/tailscale/TailscaleSocketTests.h`
- Create: `src/unittests/tailscale/TailscaleSocketTests.cpp`
- Create: `src/unittests/tailscale/CMakeLists.txt`
- Create: `src/lib/tailscale/TailscaleNode.h`
- Create: `src/lib/tailscale/TailscaleNode.cpp`
- Modify: `src/lib/CMakeLists.txt`
- Modify: `src/unittests/CMakeLists.txt`

- [ ] **Step 1: `MockTailscaleTransport.h` 및 `TailscaleNode` 실패 테스트 작성**

Create `src/unittests/tailscale/MockTailscaleTransport.h`:
- 인메모리 양방향 바이트 큐(`MockPipe`)를 제공해 `listen`, `accept`, `dial`, `read`, `write`, `closeRead`, `closeWrite`, `closeConn`, `startNode`, `waitNodeReady`, `stopNode`를 완전히 시뮬레이션하고, 테스트가 임의로 AuthURL/Ready/Error 콜백 및 dial 실패를 주입할 수 있게 구현한다.

Create `src/unittests/tailscale/TailscaleSocketTests.h` / `.cpp`:
- `testNodeStartEmitsStatusAndBecomesReady()`: `TailscaleNode::start()`가 `startNode`를 호출하고 AuthURL/Ready 이벤트를 콜백으로 전달하며 `waitReady()`가 성공하는지 검증.
- `testNodeStopUnblocksWaitReady()`: 준비 전 `stop()` 호출 시 `waitReady()`가 즉시 `false`로 풀리는지 검증.

- [ ] **Step 2: `TailscaleNode.h` / `.cpp` 구현 (TDD GREEN)**

`TailscaleNode` 책임:
- `start(hostname, stateDir)` — `ITailscaleTransport::startNode` 호출, 상태 콜백(AuthUrl/Ready/Error)을 등록된 옵저버로 전달.
- `waitReady(timeoutMs)` — `nodeId`가 준비될 때까지 대기(`stop()` 호출 시 즉시 깨어남).
- `stop()` — `ITailscaleTransport::stopNode(m_nodeId)` 호출.
- `nodeId()`, `hostname()`, `ip()`, `transport()` 접근자.

- [ ] **Step 3: 빌드 및 `TailscaleSocketTests` 실행 검증**

Run:
```bash
cmake -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix qt);$(brew --prefix openssl@3)" -DSKIP_BUILD_TESTS=ON
cmake --build build --target TailscaleSocketTests
ctest --test-dir build/src/unittests -R TailscaleSocketTests --output-on-failure
```
Expected: `TailscaleSocketTests` PASS.

- [ ] **Step 4: 커밋**

```bash
git add src/lib/CMakeLists.txt src/unittests/CMakeLists.txt src/lib/tailscale/TailscaleNode.* src/unittests/tailscale/
git commit -m "feat(tailscale): implement TailscaleNode lifecycle with unit tests"
```

---

### Task 5: `TailscaleListenSocket`, `TailscaleDataSocket`, `TailscaleSocketFactory` TDD 구현

**Files:**
- Modify: `src/unittests/tailscale/TailscaleSocketTests.h` / `.cpp`
- Create: `src/lib/tailscale/TailscaleListenSocket.h` / `.cpp`
- Create: `src/lib/tailscale/TailscaleDataSocket.h` / `.cpp`
- Create: `src/lib/tailscale/TailscaleSocketFactory.h` / `.cpp`

- [ ] **Step 1: Listen / Data / Factory 실패 테스트 추가 (RED)**

Add to `TailscaleSocketTests`:
- `testListenAcceptAndClose()`: `TailscaleListenSocket::bind()` → 클라이언트 연결 주입 → `EventTypes::ListenSocketConnecting` 발행 → `accept()`로 `IDataSocket` 획득 → `close()` 시 스레드 안전 종료 확인.
- `testDataSocketConnectSuccessAndBidirectionalStream()`: `TailscaleDataSocket::connect()` → `EventTypes::DataSocketConnected` 발행 → 서버↔클라이언트 양방향 `write()`/`read()` 바이트 무결성 + `StreamInputReady` / `StreamOutputFlushed` 이벤트 확인.
- `testDataSocketConnectFailureEmitsFailedEvent()`: Mock이 dial 실패 반환 시 `EventTypes::DataSocketConnectionFailed` 발행 확인.
- `testDataSocketShutdownAndCloseWhileBlocked()`: 블로킹된 `read` 도중 `close()` 호출 시 데드락 없이 즉시 종료 확인.
- `testSocketFactoryCreatesTailscaleSockets()`: `TailscaleSocketFactory::create()` / `createListen()`이 null이 아닌 Tailscale 소켓 반환 확인.

- [ ] **Step 2: 테스트 실행해 실패 확인 (RED)**

Run:
```bash
cmake --build build --target TailscaleSocketTests
```
Expected: Compile/test failure until sockets are implemented.

- [ ] **Step 3: `TailscaleDataSocket`, `TailscaleListenSocket`, `TailscaleSocketFactory` 구현 (GREEN)**

구현 시 핵심 불변 조건:
- `TailscaleListenSocket::bind(const NetworkAddress &addr)`: `addr.getPort()`만 사용해 백그라운드 스레드에서 `m_node->waitReady()` → `transport->listen()` → `accept()` 루프 실행.
- `TailscaleDataSocket`:
  - `connect(const NetworkAddress &addr)`: 백그라운드 Connect 스레드에서 `m_node->waitReady()` → `transport->dial(nodeId, addr.getHostname(), addr.getPort(), 15000)` → 성공 시 `DataSocketConnected` 발행 및 Read/Write 스레드 시작; 실패 시 `DataSocketConnectionFailed` 발행.
  - 서버 `accept()` 생성자: `m_connected = true`, 즉시 Read/Write 스레드 시작.
  - `write(buf, n)`: `m_outputBuffer`에 기록 후 `m_writeCv.notify_one()` (논블로킹).
  - `flush()`: `m_outputBuffer.getSize() == 0` 될 때까지 대기(또는 닫힘 시 즉시 반환).
  - `close()` / 소멸자: `m_closing = true`, `m_writeCv.notify_all()`, `transport->closeConn(connId)` 호출 후 Connect/Read/Write 스레드 모두 `join()`.
- `TailscaleSocketFactory`: `create()` → `new TailscaleDataSocket(...)`, `createListen()` → `new TailscaleListenSocket(...)`. (`SecurityLevel` 인자는 무시하고 항상 Tailscale WireGuard 전송 사용.)

- [ ] **Step 4: 빌드 및 테스트 통과 확인 (GREEN)**

Run:
```bash
cmake --build build --target TailscaleSocketTests
ctest --test-dir build/src/unittests -R TailscaleSocketTests --output-on-failure
```
Expected: All Tailscale socket tests PASS cleanly with zero hangs or leaks.

- [ ] **Step 5: 커밋**

```bash
git add src/lib/tailscale/Tailscale*.h src/lib/tailscale/Tailscale*.cpp src/unittests/tailscale/
git commit -m "feat(tailscale): implement TailscaleListenSocket, TailscaleDataSocket, and TailscaleSocketFactory"
```

---

### Task 6: Core 앱(`ServerApp`, `ClientApp`, `Client`, `ClientListener`, `Settings`) Tailscale-Only 통합

**Files:**
- Modify: `src/lib/common/Settings.h`
- Modify: `src/lib/deskflow/CMakeLists.txt`
- Modify: `src/apps/deskflow-core/CMakeLists.txt`
- Modify: `src/lib/deskflow/App.h`
- Modify: `src/lib/deskflow/ServerApp.cpp`
- Modify: `src/lib/deskflow/ClientApp.cpp`
- Modify: `src/lib/server/ClientListener.cpp`
- Modify: `src/lib/client/Client.cpp`

- [ ] **Step 1: `Settings::Tailscale` 키 추가 (`src/lib/common/Settings.h`)**

Add `struct Tailscale`:
```cpp
  struct Tailscale
  {
    inline static const auto Hostname = QStringLiteral("tailscale/hostname");
    inline static const auto StateDir = QStringLiteral("tailscale/stateDir");
  };
```
Add `QStringLiteral("tailscale")` to `m_validGroup` and `Tailscale::Hostname`, `Tailscale::StateDir` to `m_validKeys`.

- [ ] **Step 2: `App.h`에 `TailscaleNode` 소유 및 헬퍼 추가**

Add `std::shared_ptr<deskflow::tailscale::TailscaleNode> m_tailscaleNode;` + `initTailscaleNode()` / `stopTailscaleNode()` / `getTailscaleNode()` helpers.
`initTailscaleNode()`는:
- `hostname = Settings::value(Settings::Tailscale::Hostname).toString()` (비어 있으면 `"deskflow-" + Settings::value(Settings::Core::ComputerName).toString()`)
- `stateDir = Settings::value(Settings::Tailscale::StateDir).toString()` (비어 있으면 `Settings::UserDir + "/tailscale"`)
- `StatusCallback`을 통해 `CoreIpc`로 `"tailscaleAuthUrl"`, `"tailscaleReady"`, `"tailscaleError"` 전송 + 로그 기록.

- [ ] **Step 3: `ServerApp.cpp` Tailscale-Only 전환**
- `parseArgs()`: `m_deskflowAddress->resolve()` 제거 (`NetworkAddress(port)`만 설정).
- `openClientListener()`: `SecurityLevel::PlainText` 강제 (WireGuard가 E2E 암호화 담당).
- `getSocketFactory()`: `std::make_unique<deskflow::tailscale::TailscaleSocketFactory>(getEvents(), getTailscaleNode())` 반환.
- `mainLoop()`: `setSocketMultiplexer(...)` 대신 `initTailscaleNode()` 호출, `m_deskflowAddress->getPort() > 0` 체크로 `m_config->setDeskflowAddress(*m_deskflowAddress)` 설정, 종료 시 `stopTailscaleNode()`.

- [ ] **Step 4: `ClientApp.cpp`, `Client.cpp`, `ClientListener.cpp` Tailscale-Only 전환**
- `ClientApp::parseArgs()`: `netAddr.resolve()` 제거, MagicDNS 호스트명/IP와 포트만 `NetworkAddress`에 저장.
- `ClientApp::getSocketFactory()`: `new deskflow::tailscale::TailscaleSocketFactory(getEvents(), getTailscaleNode())` 반환.
- `ClientApp::mainLoop()`: `setSocketMultiplexer(...)` 대신 `initTailscaleNode()` 호출, 종료 시 `stopTailscaleNode()`.
- `ClientListener::start()`: `m_socketFactory->createListen(IArchNetwork::AddressFamily::INet, m_securityLevel)`로 null `ArchNetAddress` 역참조 방지.
- `Client::connect()`: `m_serverAddress.resolve()`와 `bindNetworkInterface(socket)` 제거, `SecurityLevel::PlainText` 사용, `m_socketFactory->create(IArchNetwork::AddressFamily::INet, SecurityLevel::PlainText)` 호출 후 `socket->connect(m_serverAddress)`.

- [ ] **Step 5: `src/lib/deskflow/CMakeLists.txt` 및 `src/apps/deskflow-core/CMakeLists.txt` 링크/번들 복사 설정**
- `app` 타겟에 `deskflow_tailscale` 링크.
- `deskflow-core` POST_BUILD에서 `${DESKFLOW_TSNET_LIB_PATH}`를 실행 파일 인접 경로(`../Frameworks` on macOS bundle, 같은 폴더 on Windows/Linux)로 복사.

- [ ] **Step 6: `deskflow-core` 빌드 확인**

Run:
```bash
cmake --build build --target deskflow-core
```
Expected: `deskflow-core` compiles and links cleanly with `libdeskflow_tsnet.dylib`.

- [ ] **Step 7: 커밋**

```bash
git add src/lib/common/Settings.h src/lib/deskflow/ src/lib/server/ClientListener.cpp src/lib/client/Client.cpp src/apps/deskflow-core/CMakeLists.txt
git commit -m "feat(core): switch ServerApp and ClientApp to Tailscale tsnet-only transport"
```

---

### Task 7: GUI(`CoreProcess`, `MainWindow`, `SettingsDialog`) Tailscale Auth URL & 상태 연동

**Files:**
- Modify: `src/lib/gui/core/CoreProcess.h` / `.cpp`
- Modify: `src/lib/gui/MainWindow.h` / `.cpp`
- Modify: `src/lib/gui/dialogs/SettingsDialog.ui` / `.cpp`

- [ ] **Step 1: `CoreProcess` IPC 시그널 추가**
- `CoreProcess.h`:
  - `void tailscaleAuthUrl(const QString &url);`
  - `void tailscaleReady(const QString &hostname, const QString &ip);`
  - `void tailscaleError(const QString &message);`
- `CoreProcess.cpp::onCoreIpcMessageReceived`:
  - `"tailscaleAuthUrl"` → `Q_EMIT tailscaleAuthUrl(args);`
  - `"tailscaleReady"` → `args.split('|')` 파싱 후 `Q_EMIT tailscaleReady(host, ip);` + `Q_EMIT secureSocket(true);` + `Q_EMIT securityLevelChanged(QStringLiteral("Tailscale WireGuard"));`
  - `"tailscaleError"` → `Q_EMIT tailscaleError(args);`

- [ ] **Step 2: `MainWindow` 로그인 다이얼로그 및 Tailscale 주소 표시 연동**
- `tailscaleAuthUrl` 수신 시:
  - 중복 팝업 방지(`m_lastTailscaleAuthUrl`).
  - 비모달 `QMessageBox`(또는 `QDialog`)로 Tailscale 로그인 안내 표시: URL, "브라우저에서 열기"(`QDesktopServices::openUrl`), "URL 복사"(`QApplication::clipboard()->setText`).
- `tailscaleReady` 수신 시:
  - 열려 있는 Auth URL 다이얼로그 자동 닫기.
  - `updateIpLabel({hostname, ip})` 호출해 메인 창 서버 주소 라벨에 로컬 IP 대신 Tailscale 호스트명과 `100.x.y.z` IP 표시.
- `tailscaleError` 수신 시:
  - `appendLogRaw`로 에러 메시지 출력.

- [ ] **Step 3: `SettingsDialog` Tailscale 호스트명 설정 및 미사용 컨트롤 비활성화**
- `SettingsDialog.ui`: 네트워크 탭에 `lblTailscaleHostname` + `lineTailscaleHostname` 입력 필드 추가 (placeholder: `deskflow-<computer-name>`).
- `SettingsDialog.cpp`:
  - `Settings::Tailscale::Hostname` 로드/저장/수정감지/기본값복원 연동.
  - `comboInterface`와 `groupSecurity`는 비활성화하고 툴팁 `"Managed automatically by Tailscale (WireGuard)"` 설정.

- [ ] **Step 4: GUI 전체 빌드 확인**

Run:
```bash
cmake --build build
```
Expected: `Deskflow` GUI + `deskflow-core` + 모든 테스트 타겟 빌드 성공.

- [ ] **Step 5: 커밋**

```bash
git add src/lib/gui/
git commit -m "feat(gui): add Tailscale Auth URL dialog, ready address display, and hostname setting"
```

---

### Task 8: 전체 테스트 스위트 실행 및 "TCP 리슨 포트 0개" 실증 검증

**Files:**
- Verify only (no code edits unless bug found)

- [ ] **Step 1: Go 테스트 (`-race`) 실행**

Run:
```bash
cd src/lib/tailscale/go && go test -race -v ./...
```
Expected: PASS (0 race warnings).

- [ ] **Step 2: C++ 전체 유닛 테스트 실행**

Run:
```bash
ctest --test-dir build/src/unittests --output-on-failure
```
Expected: 100% PASS including `TailscaleSocketTests`.

- [ ] **Step 3: `deskflow-core server` 실행 및 호스트 OS TCP 리슨 포트 0개 실증 확인**

Run:
```bash
TMP_CONF=$(mktemp -d)
TS_STATE="$TMP_CONF/ts-state"
# Launch deskflow-core server briefly in background and inspect open TCP LISTEN ports
build/Deskflow.app/Contents/MacOS/deskflow-core server --name test-mac --config /dev/null >"$TMP_CONF/server.log" 2>&1 &
PID=$!
sleep 4
echo "=== lsof TCP LISTEN for PID $PID ==="
lsof -nP -iTCP -sTCP:LISTEN -a -p "$PID" || true
echo "=== server.log ==="
cat "$TMP_CONF/server.log"
kill "$PID" 2>/dev/null || true
wait "$PID" 2>/dev/null || true
rm -rf "$TMP_CONF"
```
Expected:
- `lsof -nP -iTCP -sTCP:LISTEN -a -p $PID` output is **completely empty** (0 listening TCP ports on host OS!).
- `server.log` shows Tailscale `tsnet` startup and Auth URL (or Ready state if `TS_AUTHKEY` is set) without any TCP bind/listen calls.
