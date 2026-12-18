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
		{
			"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
			"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		},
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
