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
