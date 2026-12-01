// connect() from 'cloudflare:sockets' (also 'isere:sockets'): outbound TCP the Workers way,
// part of isère's prelude, compiled the first time an app imports it (src/engine.c,
// isere_js_builtin_module). See src/prelude.js: `g` is the global object, `native` the
// engine's natives, `shared` helpers from the core prelude.
//
//   import { connect } from 'cloudflare:sockets'
//   const socket = connect({ hostname: 'db.example.com', port: 5432 })
//   const writer = socket.writable.getWriter()
//   const reader = socket.readable.getReader()
//   await writer.write(bytes)
//   const { value, done } = await reader.read()
//   await socket.close()
//
// Streams are only the subset drivers use: getReader() with read(), cancel() and
// releaseLock(); getWriter() with write(), close() and releaseLock(). A socket belongs to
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
    var self = this;
    var addr = parseAddress(address);
    var secure = options && options.secureTransport !== undefined ? String(options.secureTransport) : 'off';
    if (secure !== 'off' && secure !== 'on') {
      throw new TypeError('secureTransport must be "off" or "on"');
    }
    this._opened = deferred();
    this._closed = deferred();
    this.opened = this._opened.promise;
    this.closed = this._closed.promise;
    this._state = 'opening';       // opening, open, closed
    this._eof = false;
    this._reads = Promise.resolve();
    this._writes = Promise.resolve();
    this._pending = [];            // [resolve, reject] of reads and writes in flight
    this._id = native.socketOpen(addr.hostname, addr.port, secure === 'on', function (err) {
      if (err) { self._fail(SocketError('connect to ' + addr.hostname + ':' + addr.port + ' failed: ' + err)); return; }
      if (self._state !== 'opening') return;
      self._state = 'open';
      self._opened.resolve({ remoteAddress: addr.hostname + ':' + addr.port });
    });
    this.readable = { getReader: function () { return new Reader(self); } };
    this.writable = { getWriter: function () { return new Writer(self); } };
  }

  Socket.prototype._settle = function (fn) {
    var pending = this._pending;
    this._pending = [];
    pending.forEach(fn);
  };

  Socket.prototype._fail = function (err) {
    if (this._state === 'closed') return;
    this._state = 'closed';
    native.socketClose(this._id);
    this._opened.reject(err);
    this._closed.reject(err);
    this._settle(function (p) { p[1](err); });
  };

  Socket.prototype.close = function () {
    if (this._state !== 'closed') {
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

  function connect(address, options) {
    return new Socket(address, options);
  }

  return { connect: connect, Socket: Socket };
})
