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
