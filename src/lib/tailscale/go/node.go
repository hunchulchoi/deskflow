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
	srv       *tsnet.Server
	ctx       context.Context
	cancel    context.CancelFunc
	readyCh   chan struct{}
	watchDone chan struct{}
	readyMu   sync.RWMutex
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
		Logf:     func(string, ...any) {},
	}

	if err := srv.Start(); err != nil {
		return nil, fmt.Errorf("tsnet start failed: %w", err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	mn := &managedNode{
		srv:       srv,
		ctx:       ctx,
		cancel:    cancel,
		readyCh:   make(chan struct{}),
		watchDone: make(chan struct{}),
		hostname:  normHost,
		sink:      sink,
	}

	if sink != nil {
		sink(statusStarting, normHost)
	}

	go mn.watchIPN()
	return mn, nil
}

func (m *managedNode) watchIPN() {
	defer close(m.watchDone)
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
		<-m.watchDone
		if m.sink != nil {
			m.sink(statusStopped, "")
		}
	})
	return err
}
