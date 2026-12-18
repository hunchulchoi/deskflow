# Deskflow Tailscale (`tsnet`) 전용 전송 계층 설계 문서

- **작성일**: 2026-12-18
- **대상 플랫폼**: macOS, Windows, Linux (크로스 플랫폼)
- **목표**: Deskflow 서버와 클라이언트 모두 내장 `tailscale.com/tsnet` 유저스페이스 네트워킹만 사용하도록 전환하여, **호스트 OS의 TCP 리슨 포트를 단 하나도 열지 않고** Tailnet 내부에서 안전하게 마우스·키보드를 공유한다.

---

## 1. 핵심 요구사항 및 비목표 (Scope)

### 요구사항
1. **Tailscale-Only (Fail-Closed)**: `ServerApp`과 `ClientApp`은 오직 `TailscaleSocketFactory`만 사용하며, 일반 OS TCP 바인딩/리슨 경로(`TCPSocketFactory` / `SocketMultiplexer`)로 폴백하지 않는다.
2. **호스트 OS TCP 포트 0개**: macOS·Windows·Linux 모든 플랫폼에서 `0.0.0.0`, LAN IP, `127.0.0.1` loopback TCP 리슨 포트를 열지 않는다. (Core ↔ GUI IPC는 기존 `QLocalServer` — Unix 도메인 소켓 / Windows Named Pipe — 를 그대로 사용한다.)
3. **이중 인증 지원 (Security-First)**:
   - 기존 저장 세션이 있으면 자동 접속한다.
   - 환경변수 `TS_AUTHKEY`가 설정되어 있으면 무인 로그인한다. (Auth Key는 설정 파일이나 디스크에 평문으로 저장하지 않는다.)
   - `TS_AUTHKEY`가 없으면 최초 1회 Tailscale 브라우저 로그인 Auth URL을 GUI 다이얼로그와 로그로 안내한다.
4. **호스트 OS DNS 비의존**: 클라이언트와 서버가 호스트 OS의 DNS(`NetworkAddress::resolve()`)에 실패하지 않고, Tailscale MagicDNS 호스트명(예: `deskflow-mac`) 또는 Tailscale IP(`100.x.y.z`)로 직접 `tsnet` 다이얼한다.
5. **전송 보안**: `tsnet`의 WireGuard(Noise + ChaCha20-Poly1305)가 종단간 암호화 및 Tailnet 기기 인증을 담당한다. 중복 암호화·지연을 방지하기 위해 Deskflow 내부 OpenSSL TLS 핸드셰이크는 비활성화(`SecurityLevel::PlainText`)하고, 서버는 `WhoIs`로 피어 Tailscale 노드/유저 신원을 로깅한다.

### 비목표 (Out of Scope)
- 기존 일반 LAN TCP 모드와의 런타임 전환 기능
- 업스트림 Deskflow PR 머지를 위한 조건부 빌드(`ENABLE_TAILSCALE=OFF`) 호환
- Tailscale ACL 정책 편집 UI 또는 Exit Node / Subnet Router 기능

---

## 2. 전체 아키텍처

```mermaid
flowchart TD
    GUI["deskflow (GUI)\nMainWindow / SettingsDialog"] <-->|"QLocalServer IPC\n(tailscaleAuthUrl, tailscaleReady, tailscaleError)"| CORE["deskflow-core\nServerApp / ClientApp"]
    CORE --> FACTORY["TailscaleSocketFactory\n(ISocketFactory)"]
    FACTORY --> LISTEN["TailscaleListenSocket\n(IListenSocket)"]
    FACTORY --> DATA["TailscaleDataSocket\n(IDataSocket, IStream)"]
    LISTEN --> TRANSPORT["ITailscaleTransport\n(C++ 인터페이스 / Mock 교체 가능)"]
    DATA --> TRANSPORT
    CORE --> NODE["TailscaleNode\n(수명·상태·인증 관리)"]
    NODE --> TRANSPORT
    TRANSPORT --> CABI["libdeskflow_tsnet\n(.dylib / .dll / .so, Go c-shared)"]
    CABI --> TSNET["tailscale.com/tsnet\n(유저스페이스 WireGuard + MagicDNS)"]
```

### 디렉토리 및 모듈 구성
- `src/lib/tailscale/go/` — Go `tsnet` C-ABI 모듈
  - `go.mod`, `go.sum`
  - `handles.go` — 스레드 안전한 `int64` 핸들 테이블 (Go 포인터를 C로 노출하지 않음)
  - `node.go` — `tsnet.Server` 래핑, 호스트명 정규화, 상태 디렉토리 `0700` 보장, `AuthURL`/상태 워처
  - `bridge.go` — `//export` C-ABI 엔트리포인트 (`cgo`)
  - `bridge_test.go` — `net.Pipe()` 및 핸들 수명·동시성 단위 테스트 (`go test -race`)
- `src/lib/tailscale/` — C++ Tailscale 전송 라이브러리 (`deskflow-tailscale`)
  - `CMakeLists.txt` — Go `c-shared` 자동 빌드 및 C++ 라이브러리 정의
  - `ITailscaleTransport.h` — 저수준 전송 추상화 인터페이스 (DIP / 테스트 Mock 지점)
  - `CgoTailscaleTransport.h/.cpp` — `libdeskflow_tsnet` C-ABI 호출 구현체
  - `TailscaleNode.h/.cpp` — 노드 시작/중지, 상태/AuthURL 콜백 → `CoreIpc` 브릿지
  - `TailscaleListenSocket.h/.cpp` — `IListenSocket` 구현 (Accept 스레드)
  - `TailscaleDataSocket.h/.cpp` — `IDataSocket` + `IStream` 구현 (Connect/Read/Write 스레드)
  - `TailscaleSocketFactory.h/.cpp` — `ISocketFactory` 구현
- `src/unittests/tailscale/` — C++ Qt Test 단위 테스트
  - `MockTailscaleTransport.h` — 인메모리 채널 기반 Mock 전송 계층
  - `TailscaleSocketTests.h/.cpp` — Listen/Data/Factory/Node 단위 테스트

---

## 3. Go `tsnet` C-ABI 명세 (`libdeskflow_tsnet`)

### 설계 원칙
- 모든 객체(Node, Listener, Conn)는 Go 내부 `handleTable`의 `int64_t` ID로 참조한다. (`<= 0`은 무효 핸들)
- 에러는 음수 에러 코드 + 호출자 제공 `errBuf` 문자열로 반환한다. (`0` 또는 읽은/쓴 바이트 수 `>= 0`이 성공)
- Go가 할당한 문자열을 C로 반환하지 않고(콜백 인자 `const char*`는 콜백 호출 중에만 유효하며 C++이 즉시 복사), 메모리 누수 및 크로스-힙 `free` 문제를 원천 차단한다.

### 상태 코드 및 콜백
```c
typedef enum {
  TS_STATUS_STARTING   = 1,
  TS_STATUS_AUTH_URL   = 2, // detail = "https://login.tailscale.com/..."
  TS_STATUS_READY      = 3, // detail = "<hostname>|<tailscale_ipv4>"
  TS_STATUS_ERROR      = 4, // detail = "<error message>"
  TS_STATUS_STOPPED    = 5,
} ts_status_kind_t;

typedef void (*ts_status_callback_t)(int kind, const char *detail, void *user_data);
```

### Export 함수 목록
```c
// 노드 생명주기 (환경변수 TS_AUTHKEY가 있으면 무인 인증, 없으면 대화형 AuthURL 발행)
int64_t ts_node_start(const char *hostname, const char *state_dir,
                      ts_status_callback_t cb, void *user_data,
                      char *err_buf, int err_buf_len);
int     ts_node_wait_ready(int64_t node_id, int timeout_ms,
                           char *host_buf, int host_buf_len,
                           char *ip_buf, int ip_buf_len,
                           char *err_buf, int err_buf_len);
int     ts_node_stop(int64_t node_id);

// 서버 리슨 / 수락
int64_t ts_listen(int64_t node_id, int port, char *err_buf, int err_buf_len);
int64_t ts_accept(int64_t listener_id,
                  char *peer_buf, int peer_buf_len,
                  char *err_buf, int err_buf_len);
int     ts_listener_close(int64_t listener_id);

// 클라이언트 다이얼 (MagicDNS 호스트명 또는 100.x.y.z 직접 전달)
int64_t ts_dial(int64_t node_id, const char *host, int port, int timeout_ms,
                char *err_buf, int err_buf_len);

// 스트림 I/O (반환값: >0 바이트 수, 0 EOF, <0 에러)
int     ts_conn_read(int64_t conn_id, void *buf, int len,
                     char *err_buf, int err_buf_len);
int     ts_conn_write(int64_t conn_id, const void *buf, int len,
                      char *err_buf, int err_buf_len);
int     ts_conn_close_read(int64_t conn_id);
int     ts_conn_close_write(int64_t conn_id);
int     ts_conn_close(int64_t conn_id);
```

### Go 구현 세부사항
- **호스트명 정규화**: 소문자 변환, `[a-z0-9-]` 외 문자는 `-`로 치환, 앞뒤 `-` 제거, 최대 63자 제한, 비어 있으면 `deskflow-node` 사용.
- **상태 디렉토리 보안**: 생성 시 `os.MkdirAll(stateDir, 0700)` 및 Unix에서 `os.Chmod(stateDir, 0700)` 적용.
- **Auth Key 처리**: `tsnet.Server.AuthKey = os.Getenv("TS_AUTHKEY")`로만 읽는다. Go 로그에 Auth Key가 출력되지 않도록 마스킹/미출력한다.
- **AuthURL 감시**: `tsnet.Server.Start()` 후 별도 고루틴이 `lc.WatchIPNBus(ctx, ipn.NotifyInitialState)`를 구독하여:
  - `n.BrowseToURL != ""` → `TS_STATUS_AUTH_URL` 콜백 발행 (중복 URL 억제)
  - `n.State == ipn.Running` → `lc.Status(ctx)`에서 DNSName/TailscaleIP를 조회해 `TS_STATUS_READY` 발행 및 `readyCh` 닫기
- **피어 신원 조회 (`WhoIs`)**: `ts_accept` 성공 시 `lc.WhoIs(ctx, conn.RemoteAddr().String())`로 피어의 Tailscale 노드명과 로그인 유저(`LoginName`)를 `peer_buf`에 `"<nodeName> (<loginName>)"` 형식으로 기록한다.

---

## 4. C++ 소켓·스레드 모델 및 Deskflow 통합

### `ITailscaleTransport` (의존성 역전 인터페이스)
`CgoTailscaleTransport`가 구현하는 순수 가상 인터페이스로, `TailscaleNode`·`TailscaleListenSocket`·`TailscaleDataSocket`은 오직 이 인터페이스만 의존한다. 이를 통해 단위 테스트에서 Go 런타임이나 네트워크 없이 완벽하게 테스트할 수 있다.

### `TailscaleNode`
- `ServerApp` / `ClientApp`이 `std::shared_ptr<TailscaleNode>`로 소유한다.
- `start()` 호출 시:
  - `Settings::Tailscale::Hostname`이 비어 있으면 `deskflow-<computerName>`을 사용한다.
  - `Settings::Tailscale::StateDir`이 비어 있으면 `<Settings::UserDir>/tailscale`을 사용한다.
  - 상태 콜백을 받아 `CoreIpc`로 전달한다:
    - `TS_STATUS_AUTH_URL` → `LOG_INFO("Tailscale login required: %s", ...)` + `ipcSendToClient("tailscaleAuthUrl", url)`
    - `TS_STATUS_READY` → `LOG_INFO("Tailscale ready: %s (%s)", ...)` + `ipcSendToClient("tailscaleReady", hostname + "|" + ip)`
    - `TS_STATUS_ERROR` → `LOG_ERR(...)` + `ipcSendToClient("tailscaleError", err)`
- `ensureReady(timeoutMs)`로 `bind()` / `connect()` 시점이 노드 준비 완료를 기다리도록 동기화한다(단, `stop()` 시 즉시 중단 가능).

### `TailscaleListenSocket` (`IListenSocket`)
- `bind(const NetworkAddress &addr)`:
  - `m_port = addr.getPort()` 저장.
  - 전용 백그라운드 Accept 스레드에서:
    1. `m_node->waitReady()` 대기 (최초 브라우저 로그인 중에도 이벤트 루프를 막지 않음!)
    2. `transport->listen(nodeId, m_port)` 호출
    3. 루프: `transport->accept(listenerId)` → 새 `connId`를 `m_acceptedQueue`에 넣고 `m_events->addEvent(Event(EventTypes::ListenSocketConnecting, this))` 발행
- `accept()`:
  - `m_acceptedQueue`에서 `connId`를 꺼내 이미 연결된 상태의 `std::make_unique<TailscaleDataSocket>(...)` 반환.
- `close()` / 소멸자:
  - `m_closing = true` 설정 → `transport->closeListener(listenerId)` 및 `m_node` 대기 취소 → Accept 스레드 `join()`.

### `TailscaleDataSocket` (`IDataSocket`, `IStream`)
- **두 가지 생성 경로**:
  1. **클라이언트 (미연결)**: `connect(addr)` 호출 시 Connect 스레드 시작 → `m_node->waitReady()` → `transport->dial(nodeId, addr.getHostname(), addr.getPort(), 15000)` → 성공 시 `DataSocketConnected` 발행 후 Read/Write 스레드 기동, 실패 시 `DataSocketConnectionFailed` 발행.
  2. **서버 `accept()` (이미 연결됨)**: 생성 직후 Read/Write 스레드 기동.
- **Read 스레드**:
  - `transport->read(connId, buf, 16384)` 반복.
  - `n > 0`: `m_mutex` 잠금 → `m_inputBuffer.write(buf, n)` → 이전에 비어 있었다면 `EventTypes::StreamInputReady` 발행.
  - `n == 0` (EOF): `m_readable = false` → `EventTypes::StreamInputShutdown` 발행 후 종료.
  - `n < 0`: `m_closing`이 아니면 `EventTypes::StreamInputShutdown` (또는 치명적 오류 플래그 설정) 후 종료.
- **Write 경로 (논블로킹)**:
  - `write(buf, n)`는 `m_mutex` 하에 `m_outputBuffer.write(buf, n)`만 수행하고 `m_writeCv.notify_one()` 호출 후 즉시 반환한다. (마우스/키보드 이벤트 루프 블로킹 0)
  - Write 스레드가 `m_outputBuffer`에서 청크를 꺼내 `transport->write(connId, ...)`를 완료할 때까지 전송한다.
  - 버퍼가 비면 `m_flushed` 조건변수 notify 및 `EventTypes::StreamOutputFlushed` 발행.
  - 전송 오류 시 `m_writable = false` 및 `EventTypes::StreamOutputError` / `EventTypes::StreamOutputShutdown` 발행.
- **종료 안전성 (`close()` / 소멸자)**:
  - `m_closing = true`, `m_writeCv.notify_all()`, `transport->closeConn(connId)` 호출 → 블로킹 중인 Read/Write/Dial 해제 → 모든 스레드 `join()` 완료 후 멤버 해제.

### 기존 Core 코드 통합 지점
1. **`ServerApp.cpp`**:
   - `parseArgs()`: `m_deskflowAddress->resolve()` 호출 제거 (호스트명/포트만 유지).
   - `openClientListener()`: `SecurityLevel::PlainText` 강제 (WireGuard가 암호화 담당), `TailscaleSocketFactory` 사용.
   - `getSocketFactory()`: `std::make_unique<TailscaleSocketFactory>(...)` 반환 (`TCPSocketFactory` 제거).
   - `SocketMultiplexer` 생성/사용 제거.
2. **`ClientListener.cpp`**:
   - `start()`: `ARCH->getAddrFamily(m_address.getAddress())` 대신 `IArchNetwork::AddressFamily::INet` 전달 (`m_address.getAddress()`가 null이어도 안전).
3. **`ClientApp.cpp` & `Client.cpp`**:
   - `ClientApp::parseArgs()`: OS DNS `resolve()` 제거, 입력된 Tailscale 호스트명(예: `deskflow-mac` 또는 `deskflow-mac:24800`)과 포트만 `NetworkAddress`에 저장.
   - `Client::connect()`: `m_serverAddress.resolve()`와 `bindNetworkInterface()` 제거, `SecurityLevel::PlainText` 사용, `m_socketFactory->create(IArchNetwork::AddressFamily::INet, SecurityLevel::PlainText)` 호출 후 `socket->connect(m_serverAddress)`.
   - `ClientApp::getSocketFactory()`: `new TailscaleSocketFactory(...)` 반환.

---

## 5. 설정 및 GUI UX

### `Settings` 추가 키 (`src/lib/common/Settings.h`)
- `Settings::Tailscale::Hostname` (`"tailscale/hostname"`, 기본 `""` → 런타임에 `deskflow-<computerName>`)
- `Settings::Tailscale::StateDir` (`"tailscale/stateDir"`, 기본 `""` → 런타임에 `<UserDir>/tailscale`)
- `m_validGroup`에 `"tailscale"`, `m_validKeys`에 위 두 키 추가.
- `TS_AUTHKEY`는 환경변수 전용으로 `Settings` 키를 만들지 않는다.

### `CoreProcess` ↔ `MainWindow` / `SettingsDialog`
- **`CoreProcess.cpp`**:
  - IPC 명령 3개 수신 및 Qt 시그널 방출:
    - `tailscaleAuthUrl(QString url)`
    - `tailscaleReady(QString hostname, QString ip)`
    - `tailscaleError(QString message)`
- **`MainWindow.cpp`**:
  - `tailscaleAuthUrl` 수신 시: 로그인 안내 다이얼로그 표시(URL 텍스트, "브라우저에서 열기" 버튼 `QDesktopServices::openUrl`, "URL 복사" 버튼). 동일 URL 중복 팝업 방지.
  - `tailscaleReady` 수신 시: 기존 로컬 IP 라벨(`updateIpLabel`)을 Tailscale 호스트명과 IP (`deskflow-mac (100.x.y.z)`)로 갱신하고 로그인 다이얼로그가 열려 있으면 자동 닫기.
  - `tailscaleError` 수신 시: 로그에 기록하고 상태 안내 표시.
- **`SettingsDialog`**:
  - Tailscale 노드 호스트명 입력 필드 추가.
  - 일반 네트워크 인터페이스 선택(`comboInterface`)과 TLS 그룹(`groupSecurity`)은 Tailscale 전용 모드에서 비활성화하고 "Tailscale WireGuard 전용 모드에서는 자동 관리됩니다" 툴팁 표시.

---

## 6. CMake 크로스 플랫폼 빌드 통합

- `src/lib/tailscale/CMakeLists.txt`:
  - `find_program(GO_EXECUTABLE go REQUIRED)`로 Go 툴체인 확인.
  - 플랫폼별 출력 파일 결정:
    - macOS: `libdeskflow_tsnet.dylib` (`@rpath/libdeskflow_tsnet.dylib` install_name 설정)
    - Linux: `libdeskflow_tsnet.so`
    - Windows: `deskflow_tsnet.dll` (+ MSVC 링크용 `.def` → `lib.exe /def:... /out:deskflow_tsnet.lib`)
  - `add_custom_command`로 `CGO_ENABLED=1 go build -buildmode=c-shared` 실행 (`go.mod`, `*.go` 변경 시 자동 재빌드).
  - 생성된 공유 라이브러리를 빌드 출력 디렉토리(`bin/` 및 macOS `.app/Contents/Frameworks/`)로 복사하여 실행 시 즉시 로드되도록 구성.

---

## 7. 테스트 및 검증 전략

### 1) Go 단위 테스트 (`go test -race -v ./...`)
- `normalizeHostname`: 공백·대문자·특수문자·빈 문자열·63자 초과 경계 케이스
- `handleTable`: 등록/조회/삭제/중복 삭제/동시 접근 레이스 프리 검증
- `ensureStateDir`: 디렉토리 자동 생성 및 Unix `0700` 권한 검증
- `conn` 스트림 브릿지: `net.Pipe()`를 핸들 테이블에 등록해 `read`/`write`/`close_read`/`close_write`/`close` 및 닫힌 핸들 에러 처리 검증

### 2) C++ 단위 테스트 (`TailscaleSocketTests`, Qt Test)
- `MockTailscaleTransport` (인메모리 파이프)를 주입해 네트워크 없이 실행:
  - `TailscaleListenSocket`: `bind` → `ListenSocketConnecting` 이벤트 → `accept` → `close` 시 스레드 정상 종료
  - `TailscaleDataSocket`:
    - 비동기 `connect` 성공 → `DataSocketConnected` 발행
    - 비동기 `connect` 실패 → `DataSocketConnectionFailed` 발행
    - 서버↔클라이언트 양방향 `write`/`read` 데이터 무결성 및 `StreamInputReady`/`StreamOutputFlushed` 발행
    - `shutdownInput`/`shutdownOutput` 및 `close()` 중 블로킹 해제 안전성
  - `TailscaleSocketFactory`: 항상 Tailscale 소켓 생성 확인

### 3) macOS 실제 빌드 및 "포트 0개" 실증 검증
- `cmake -B build -G Ninja` & `cmake --build build`로 `deskflow-core`, `deskflow`, 유닛 테스트 전체 빌드 성공 확인
- `ctest --test-dir build --output-on-failure` 전체 통과 확인
- `deskflow-core server` 실행 후:
  - `lsof -nP -iTCP -sTCP:LISTEN -a -p <pid>` 출력이 **비어 있음(리슨 포트 0개)** 확인
  - 로그에 Tailscale Auth URL(또는 `TS_AUTHKEY` 연결 시 Ready 호스트명/IP)이 정상 출력됨을 확인
