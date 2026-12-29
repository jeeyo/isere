// connect() from 'isere:sockets': outbound TCP, shaped like Workers' connect(),
// part of isère's prelude, compiled the first time an app imports it (src/engine.c,
// isere_js_builtin_module). See src/prelude.js: `g` is the global object, `native` the
// engine's natives, `shared` helpers from the core prelude.
//
//   import { connect } from 'isere:sockets'
//   const socket = connect({ hostname: 'db.example.com', port: 5432 })
//   const writer = socket.writable.getWriter()
//   const reader = socket.readable.getReader()
//   await writer.write(bytes)
//   const { value, done } = await reader.read()
//   await socket.close()
//
// Streams are only the subset drivers use: getReader() with read(), cancel() and
// releaseLock(); getWriter() with write(), close() and releaseLock(). With
// secureTransport: "starttls", socket.startTls() returns a TLS socket over the same
// connection (a protocol's STARTTLS, Postgres' SSLRequest). A socket belongs to
// the request that opened it and is closed when that request has responded.
(function (g, native, shared) {
  'use strict';

  var toBytes = shared.toBytes;

  function noop() {}

  function deferred() {
    var d = {};
    d.promise = new Promise(function (resolve, reject) { d.resolve = resolve; d.reject = reject; });
    d.promise.then(noop, noop);   // a rejection nobody waits for is not an unhandled one
    return d;
  }

  function parseAddress(address) {
    var hostname, port;
    if (typeof address === 'string') {
      var colon = address.lastIndexOf(':');
      if (colon <= 0) throw new TypeError('the address must be "host:port"');
      hostname = address.slice(0, colon);
      port = Number(address.slice(colon + 1));
    } else if (address !== null && typeof address === 'object') {
      hostname = String(address.hostname);
      port = Number(address.port);
    } else {
      throw new TypeError('connect() takes "host:port" or { hostname, port }');
    }
    if (!hostname || !(port >= 1 && port <= 65535) || port % 1 !== 0) {
      throw new TypeError('bad address: ' + hostname + ':' + port);
    }
    return { hostname: hostname, port: port };
  }

  function SocketError(message) {
    var e = new Error(message);
    e.name = 'SocketError';
    return e;
  }

  // ------------------------------------------------------------------- Socket

  function Socket(address, options) {
    var addr = parseAddress(address);
    var secure = options && options.secureTransport !== undefined ? String(options.secureTransport) : 'off';
    if (secure !== 'off' && secure !== 'on' && secure !== 'starttls') {
      throw new TypeError('secureTransport must be "off", "on" or "starttls"');
    }
    init(this, addr, secure);
    this._id = native.socketOpen(addr.hostname, addr.port, secure === 'on', this._onOpen('connect to'));
  }

  function handedOver(socket) { return socket._state === 'upgraded' || socket._state === 'parked'; }
  function handedOverWhy(socket) {
    return socket._state === 'parked' ? 'the socket was parked' : 'startTls() took this socket over';
  }

  function init(socket, addr, secure) {
    socket._addr = addr;
    socket._secure = secure;
    socket._opened = deferred();
    socket._closed = deferred();
    socket.opened = socket._opened.promise;
    socket.closed = socket._closed.promise;
    socket._state = 'opening';     // opening, open, closed, or handed over: upgraded (to startTls()'s
                                   // socket) or parked (to the runtime)
    socket._eof = false;
    socket._reads = Promise.resolve();
    socket._writes = Promise.resolve();
    socket._pending = [];          // [resolve, reject, side] of reads and writes in flight
    socket.readable = { getReader: function () { return new Reader(socket); } };
    socket.writable = { getWriter: function () { return new Writer(socket); } };
  }

  // the callback that ends opening: a connect, or startTls()'s handshake
  Socket.prototype._onOpen = function (what) {
    var self = this;
    var addr = this._addr;
    return function (err) {
      if (err) { self._fail(SocketError(what + ' ' + addr.hostname + ':' + addr.port + ' failed: ' + err)); return; }
      if (self._state !== 'opening') return;
      self._state = 'open';
      self._opened.resolve({ remoteAddress: addr.hostname + ':' + addr.port });
    };
  };

  // TLS over this connection, as Workers does it: a new Socket for the rest of it, and this
  // one unusable (its readers and writers included). Needs secureTransport: "starttls".
  // { checkHostname: false } (isère's own) verifies the chain only, not the name in it.
  Socket.prototype.startTls = function (options) {
    if (this._secure !== 'starttls') throw new TypeError('startTls() needs connect() with secureTransport: "starttls"');
    if (this._state !== 'open') throw new TypeError('startTls() needs an open socket');
    if (this._pending.length) throw new TypeError('startTls() needs no reads or writes in progress');
    var host = options && options.expectedServerHostname !== undefined
      ? String(options.expectedServerHostname) : this._addr.hostname;
    var tls = Object.create(Socket.prototype);
    init(tls, this._addr, 'on');
    tls._id = this._id;
    native.socketStartTls(this._id, host, tls._onOpen('TLS with'), Boolean(options && options.checkHostname === false));
    this._state = 'upgraded';
    this._closed.resolve();
    return tls;
  };

  Socket.prototype._settle = function (fn) {
    var pending = this._pending;
    this._pending = [];
    pending.forEach(fn);
  };

  Socket.prototype._fail = function (err) {
    if (this._state === 'closed' || handedOver(this)) return;
    this._state = 'closed';
    native.socketClose(this._id);
    this._opened.reject(err);
    this._closed.reject(err);
    this._settle(function (p) { p[1](err); });
  };

  Socket.prototype.close = function () {
    // after startTls() the connection is the new socket's to close
    if (this._state !== 'closed' && !handedOver(this)) {
      var wasOpening = this._state === 'opening';
      this._state = 'closed';
      native.socketClose(this._id);
      if (wasOpening) this._opened.reject(SocketError('the socket was closed before it opened'));
      // reads in flight end; writes in flight fail
      this._settle(function (p) { if (p[2] === 'read') p[0]({ value: undefined, done: true }); else p[1](SocketError('the socket is closed')); });
      this._closed.resolve();
    }
    return this.closed;
  };

  // runs op once the socket is open, after the operations queued before it on that side
  Socket.prototype._queue = function (side, op) {
    var self = this;
    var run = function () {
      return self.opened.then(function () {
        return new Promise(function (resolve, reject) {
          var entry = [resolve, reject, side];
          var done = function () { var i = self._pending.indexOf(entry); if (i >= 0) self._pending.splice(i, 1); };
          entry[0] = function (v) { done(); resolve(v); };
          entry[1] = function (e) { done(); reject(e); };
          self._pending.push(entry);
          op(entry[0], entry[1]);
        });
      });
    };
    var p = this[side === 'read' ? '_reads' : '_writes'].then(run, run);
    if (side === 'read') this._reads = p.then(noop, noop); else this._writes = p.then(noop, noop);
    return p;
  };

  Socket.prototype._read = function () {
    var self = this;
    if (handedOver(this)) return Promise.reject(new TypeError(handedOverWhy(this)));
    if (this._eof || this._state === 'closed') return Promise.resolve({ value: undefined, done: true });
    return this._queue('read', function (resolve, reject) {
      if (self._eof || self._state !== 'open') { resolve({ value: undefined, done: true }); return; }
      var got = function (value) {
        if (value === null) {
          self._eof = true;
          resolve({ value: undefined, done: true });
          // the peer is done: without half-open sockets, so are we
          self.close();
        } else {
          resolve({ value: value, done: false });
        }
      };
      var r;
      try {
        r = native.socketRead(self._id, function (err, value) {
          if (err) { self._fail(SocketError('receive failed: ' + err)); return; }
          got(value);
        });
      } catch (e) {
        reject(e);
        return;
      }
      if (r !== undefined) got(r);
    });
  };

  Socket.prototype._write = function (chunk) {
    var self = this;
    if (handedOver(this)) return Promise.reject(new TypeError(handedOverWhy(this)));
    if (this._state === 'closed') return Promise.reject(SocketError('the socket is closed'));
    var bytes = typeof chunk === 'string' ? new TextEncoder().encode(chunk) : toBytes(chunk);
    return this._queue('write', function (resolve, reject) {
      if (self._state !== 'open') { reject(SocketError('the socket is closed')); return; }
      var done;
      try {
        done = native.socketWrite(self._id, bytes, function (err) {
          if (err) { self._fail(SocketError('send failed: ' + err)); return; }
          resolve();
        });
      } catch (e) {
        reject(e);
        return;
      }
      if (done) resolve();
    });
  };

  // ------------------------------------------------------- readers, writers

  function Reader(socket) {
    if (socket._reader) throw new TypeError('the readable side is locked to another reader');
    socket._reader = this;
    this._socket = socket;
    this.closed = socket.closed;
  }
  Reader.prototype.read = function () {
    if (this._socket === null) return Promise.reject(new TypeError('the reader was released'));
    return this._socket._read();
  };
  Reader.prototype.cancel = function () {
    return this._socket === null ? Promise.resolve() : this._socket.close();
  };
  Reader.prototype.releaseLock = function () {
    if (this._socket !== null) this._socket._reader = null;
    this._socket = null;
  };

  function Writer(socket) {
    if (socket._writer) throw new TypeError('the writable side is locked to another writer');
    socket._writer = this;
    this._socket = socket;
    this.closed = socket.closed;
    this.ready = socket.opened.then(noop);
    this.ready.then(noop, noop);
  }
  Writer.prototype.write = function (chunk) {
    if (this._socket === null) return Promise.reject(new TypeError('the writer was released'));
    return this._socket._write(chunk);
  };
  // closes the whole socket once what was written has gone out: isère has no half-open sockets
  Writer.prototype.close = function () {
    var socket = this._socket;
    if (socket === null) return Promise.reject(new TypeError('the writer was released'));
    return socket._writes.then(function () { return socket.close(); });
  };
  Writer.prototype.releaseLock = function () {
    if (this._socket !== null) this._socket._writer = null;
    this._socket = null;
  };

  // Parking: an idle open socket handed to isère under key, to outlive this request; a later
  // request's unpark(key) gets it back (a connection pool). While parked it is closed if the
  // peer sends anything or closes, after options.idleMs (default 5 minutes; 0 for never), or
  // when another socket is parked under the same key. This socket can't be used afterwards.
  function park(socket, key, options) {
    if (!(socket instanceof Socket)) throw new TypeError('park() takes a socket from connect()');
    if (socket._state !== 'open' || socket._eof) throw new TypeError('park() needs an open socket');
    if (socket._pending.length) throw new TypeError('park() needs no reads or writes in progress');
    var idle = options && options.idleMs !== undefined ? Number(options.idleMs) : 300000;
    native.socketPark(socket._id, String(key), idle >= 0 ? idle : 0);
    socket._state = 'parked';
    socket._closed.resolve();
  }

  // the socket parked under key, now this request's, or null
  function unpark(key) {
    var id = native.socketUnpark(String(key));
    if (!id) return null;
    var socket = Object.create(Socket.prototype);
    init(socket, { hostname: String(key), port: 0 }, 'off');
    socket._id = id;
    socket._state = 'open';
    socket._opened.resolve({ remoteAddress: '' });
    return socket;
  }

  function connect(address, options) {
    return new Socket(address, options);
  }

  return { connect: connect, park: park, unpark: unpark, Socket: Socket };
})
