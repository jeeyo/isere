// WebSocketPair and WebSocket, part of isère's prelude, compiled the first time a
// handler touches them. See src/prelude.js: `g` is the global object, `native` the
// engine's natives, `shared` helpers from the core prelude.
//
// Server-side WebSockets the Cloudflare Workers way:
//
//   const [client, server] = Object.values(new WebSocketPair())
//   server.accept()
//   server.addEventListener('message', (event) => server.send(event.data))
//   return new Response(null, { status: 101, webSocket: client })
//
// `client` goes back in the Response; `server` is the end the handler uses. The
// socket's id is the upgrade request's id: events reach it through
// __isere_dispatch.ws (shared.sockets maps ids to server ends).
(function (g, native, shared) {
  'use strict';

  var toBytes = shared.toBytes;
  var DOMException = shared.DOMException;
  var sockets = shared.sockets;

  var CONNECTING = 0, OPEN = 1, CLOSING = 2, CLOSED = 3;

  function MessageEvent(type, init) {
    init = init || {};
    this.type = String(type);
    this.data = init.data;
  }

  function CloseEvent(type, init) {
    init = init || {};
    this.type = String(type);
    this.code = init.code === undefined ? 0 : init.code;
    this.reason = init.reason === undefined ? '' : String(init.reason);
    this.wasClean = !!init.wasClean;
  }

  // instances only come from WebSocketPair: isère can't open outgoing sockets
  function WebSocket() {
    throw new TypeError('isère has no outgoing WebSockets; use new WebSocketPair() in a handler');
  }
  WebSocket.CONNECTING = CONNECTING;
  WebSocket.OPEN = OPEN;
  WebSocket.CLOSING = CLOSING;
  WebSocket.CLOSED = CLOSED;

  function make(server) {
    var ws = Object.create(WebSocket.prototype);
    ws._server = server;
    ws._peer = null;
    ws._id = 0;              // set once its Response has been sent
    ws._accepted = false;
    ws._used = false;
    ws._queue = [];          // events that arrive before accept()
    ws._outbox = [];         // messages sent before the Response
    ws._pendingClose = null;
    ws._listeners = { message: [], close: [], error: [] };
    ws.readyState = CONNECTING;
    ws.onmessage = null;
    ws.onclose = null;
    ws.onerror = null;
    return ws;
  }

  function serverOnly(ws, what) {
    if (!ws._server) throw new TypeError('the client end of a WebSocketPair goes in the Response; ' + what + ' the server end');
  }

  WebSocket.prototype.accept = function () {
    serverOnly(this, 'accept()');
    if (this._accepted) throw DOMException('accept() was already called', 'InvalidStateError');
    this._accepted = true;
    if (this.readyState === CONNECTING) this.readyState = OPEN;
    var queued = this._queue;
    this._queue = [];
    var self = this;
    if (queued.length) {
      queueMicrotask(function () {
        queued.forEach(function (ev) { self._dispatch(ev); });
      });
    }
  };

  WebSocket.prototype.send = function (data) {
    serverOnly(this, 'send() on');
    if (!this._accepted) throw DOMException('call accept() before send()', 'InvalidStateError');
    if (this.readyState !== OPEN) throw DOMException('the WebSocket is closing or closed', 'InvalidStateError');
    var text = typeof data === 'string';
    var payload = text ? data : toBytes(data);
    if (this._id === 0) {
      this._outbox.push(payload);
      return;
    }
    native.wsSend(this._id, payload, text);
  };

  WebSocket.prototype.close = function (code, reason) {
    serverOnly(this, 'close()');
    if (code === undefined) code = 1000;
    code = Number(code);
    if (code !== 1000 && !(code >= 3000 && code <= 4999)) {
      throw DOMException('close code must be 1000 or 3000-4999', 'InvalidAccessError');
    }
    reason = reason === undefined ? '' : String(reason);
    if (native.utf8Encode(reason).length > 123) throw DOMException('close reason is over 123 bytes', 'SyntaxError');
    if (this.readyState === CLOSING || this.readyState === CLOSED) return;
    this.readyState = CLOSING;
    if (this._id === 0) this._pendingClose = [code, reason];
    else native.wsClose(this._id, code, reason);
  };

  WebSocket.prototype.addEventListener = function (type, fn) {
    var list = this._listeners[type];
    if (list && typeof fn === 'function' && list.indexOf(fn) < 0) list.push(fn);
  };

  WebSocket.prototype.removeEventListener = function (type, fn) {
    var list = this._listeners[type];
    var i = list ? list.indexOf(fn) : -1;
    if (i >= 0) list.splice(i, 1);
  };

  WebSocket.prototype._dispatch = function (ev) {
    var fns = this._listeners[ev.type].slice();
    var on = this['on' + ev.type];
    if (typeof on === 'function') fns.push(on);
    for (var i = 0; i < fns.length; i++) {
      // one listener's error doesn't stop the others or close the socket
      try { fns[i].call(this, ev); } catch (e) { console.error('WebSocket ' + ev.type + ' listener failed:', e); }
    }
  };

  WebSocket.prototype._deliver = function (ev) {
    if (this._accepted) this._dispatch(ev);
    else this._queue.push(ev);
  };

  // from __isere_dispatch.ws: type 0 text, 1 binary (a Uint8Array), 2 closed
  WebSocket.prototype._event = function (type, data, code) {
    if (type === 2) {
      delete sockets[this._id];
      this.readyState = CLOSED;
      this._deliver(new CloseEvent('close', { code: code, reason: data, wasClean: code !== 1006 }));
      return;
    }
    if (this.readyState !== OPEN && this.readyState !== CONNECTING) return;
    this._deliver(new MessageEvent('message', {
      data: type === 0 ? data : data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength),
    }));
  };

  // send() in src/prelude.js: the Response carrying `this` (a client end) goes out
  WebSocket.prototype._respond = function (id, flat) {
    var server = this._peer;
    if (this._server || !server || server._used) {
      throw new TypeError('webSocket must be the unused client end of a WebSocketPair');
    }
    server._used = true;
    if (!native.respond(id, 101, flat, undefined, true)) {
      // not an upgrade request, or no room: the error response went out instead
      server.readyState = CLOSED;
      server._deliver(new CloseEvent('close', { code: 1006, reason: 'upgrade failed', wasClean: false }));
      return;
    }
    server._id = id;
    sockets[id] = server;
    var outbox = server._outbox;
    server._outbox = [];
    for (var i = 0; i < outbox.length; i++) {
      native.wsSend(id, outbox[i], typeof outbox[i] === 'string');
    }
    if (server._pendingClose) native.wsClose(id, server._pendingClose[0], server._pendingClose[1]);
  };

  function WebSocketPair() {
    var client = make(false);
    var server = make(true);
    client._peer = server;
    server._peer = client;
    this[0] = client;
    this[1] = server;
  }

  return {
    WebSocket: WebSocket,
    WebSocketPair: WebSocketPair,
    MessageEvent: MessageEvent,
    CloseEvent: CloseEvent,
  };
})
