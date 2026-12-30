// isère's JS prelude, evaluated by both engines before any app module.
//
// The engine binding provides one object of natives (`__isere`, removed from the
// global object once this has run). Everything handlers see is built here, once
// for both engines: console, timers, TextEncoder/TextDecoder, atob/btoa,
// Headers/Request/Response, URL, fetch, WebSocketPair and a crypto.subtle subset, following the
// Cloudflare Workers API so handlers stay portable.
//
// The app's index.js is the handler, in the Workers style:
//   export default { async fetch(request, env, ctx) { return new Response(...) } }
//
// Written for JerryScript's ES2020 subset: no optional chaining or nullish coalescing.
(function (native) {
  'use strict';

  var g = globalThis;

  var env = JSON.parse(native.config);
  if (native.overrides) {
    var overrides = JSON.parse(native.overrides);
    for (var key in overrides) env[key] = overrides[key];
  }

  // ---------------------------------------------------------------- console

  function format(v) {
    if (typeof v === 'string') return v;
    if (v instanceof Error) return v.stack ? String(v) + '\n' + v.stack : String(v);
    if (typeof v === 'function') return '[Function]';
    if (v !== null && typeof v === 'object') {
      try { return JSON.stringify(v); } catch (e) { return String(v); }
    }
    return String(v);
  }

  function logger(level) {
    return function () {
      var parts = [];
      for (var i = 0; i < arguments.length; i++) parts.push(format(arguments[i]));
      native.log(level, parts.join(' '));
    };
  }

  g.console = {
    log: logger(0), info: logger(0), debug: logger(0), trace: logger(0),
    warn: logger(1), error: logger(2),
  };

  // ----------------------------------------------------------------- timers

  function timer(repeat) {
    return function (fn, ms) {
      if (typeof fn !== 'function') throw new TypeError('callback is not a function');
      var args = Array.prototype.slice.call(arguments, 2);
      var cb = args.length ? function () { fn.apply(undefined, args); } : fn;
      var delay = Number(ms);
      return native.setTimer(cb, delay > 0 ? delay : 0, repeat);
    };
  }

  g.setTimeout = timer(false);
  g.setInterval = timer(true);
  g.clearTimeout = g.clearInterval = function (id) {
    if (typeof id === 'number' && id > 0) native.clearTimer(id);
  };
  g.queueMicrotask = function (fn) { Promise.resolve().then(fn); };
  g.performance = { now: function () { return native.now(); } };

  // ------------------------------------------------------------------ bytes

  // an incoming request's body, left in the receive buffer until a handler reads it
  function PendingBody(id) { this.id = id; }

  function toBytes(data) {
    if (data === undefined || data === null) return new Uint8Array(0);
    if (data instanceof Uint8Array) return data;
    if (data instanceof PendingBody) return native.requestBody(data.id, 1);
    if (data instanceof ArrayBuffer) return new Uint8Array(data);
    if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    return native.utf8Encode(String(data));
  }

  function TextEncoder() {}
  TextEncoder.prototype.encoding = 'utf-8';
  TextEncoder.prototype.encode = function (s) { return native.utf8Encode(s === undefined ? '' : String(s)); };
  g.TextEncoder = TextEncoder;

  function TextDecoder(label) {
    if (label !== undefined && !/^utf-?8$/i.test(String(label))) throw new RangeError('only utf-8 is supported');
  }
  TextDecoder.prototype.encoding = 'utf-8';
  TextDecoder.prototype.decode = function (data) {
    return data === undefined ? '' : native.utf8Decode(toBytes(data));
  };
  g.TextDecoder = TextDecoder;

  function DOMException(message, name) {
    var e = new Error(message);
    e.name = name || 'Error';
    return e;
  }

  // binary strings <-> base64, in C: a JS loop over every character is slow on both engines
  g.atob = function (s) {
    try { return native.atob(String(s)); } catch (e) { throw DOMException('invalid base64', 'InvalidCharacterError'); }
  };
  g.btoa = function (s) {
    try { return native.btoa(String(s)); } catch (e) { throw DOMException('characters outside Latin-1', 'InvalidCharacterError'); }
  };

  // ---------------------------------------------------------------- Headers

  function Headers(init) {
    this._names = [];
    this._values = [];
    if (init instanceof Headers) {
      for (var i = 0; i < init._names.length; i++) this.append(init._names[i], init._values[i]);
    } else if (Array.isArray(init)) {
      for (var j = 0; j < init.length; j++) this.append(init[j][0], init[j][1]);
    } else if (init !== undefined && init !== null) {
      var keys = Object.keys(init);
      for (var k = 0; k < keys.length; k++) {
        var v = init[keys[k]];
        if (v !== undefined && v !== null) this.append(keys[k], v);
      }
    }
  }
  Headers.prototype._find = function (name) {
    return this._names.indexOf(String(name).toLowerCase());
  };
  Headers.prototype.append = function (name, value) {
    var i = this._find(name);
    if (i >= 0) this._values[i] += ', ' + String(value);
    else { this._names.push(String(name).toLowerCase()); this._values.push(String(value)); }
  };
  Headers.prototype.set = function (name, value) {
    var i = this._find(name);
    if (i >= 0) this._values[i] = String(value);
    else this.append(name, value);
  };
  Headers.prototype.get = function (name) {
    var i = this._find(name);
    return i >= 0 ? this._values[i] : null;
  };
  Headers.prototype.has = function (name) { return this._find(name) >= 0; };
  Headers.prototype['delete'] = function (name) {
    var i = this._find(name);
    if (i >= 0) { this._names.splice(i, 1); this._values.splice(i, 1); }
  };
  Headers.prototype.forEach = function (fn, thisArg) {
    for (var i = 0; i < this._names.length; i++) fn.call(thisArg, this._values[i], this._names[i], this);
  };
  Headers.prototype.entries = function () {
    var out = [];
    for (var i = 0; i < this._names.length; i++) out.push([this._names[i], this._values[i]]);
    return out[Symbol.iterator]();
  };
  Headers.prototype.keys = function () { return this._names.slice()[Symbol.iterator](); };
  Headers.prototype.values = function () { return this._values.slice()[Symbol.iterator](); };
  Headers.prototype[Symbol.iterator] = Headers.prototype.entries;
  g.Headers = Headers;

  // ------------------------------------------------------- Request, Response

  function bodyText(body) {
    if (body === null || body === undefined) return '';
    if (typeof body === 'string') return body;
    if (body instanceof PendingBody) return native.requestBody(body.id, 0);
    return native.utf8Decode(toBytes(body));
  }

  function bodyBytes(body) {
    if (body instanceof PendingBody) return native.requestBody(body.id, 1).buffer;
    var bytes = toBytes(body);
    return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
  }

  var BodyMixin = {
    text: function () { this.bodyUsed = true; return Promise.resolve(bodyText(this._body)); },
    json: function () {
      this.bodyUsed = true;
      var body = this._body;
      return new Promise(function (resolve) { resolve(JSON.parse(bodyText(body))); });
    },
    arrayBuffer: function () { this.bodyUsed = true; return Promise.resolve(bodyBytes(this._body)); },
  };

  function Response(body, init) {
    init = init || {};
    this.status = init.status === undefined ? 200 : init.status;
    this.statusText = init.statusText === undefined ? '' : String(init.statusText);
    this.headers = new Headers(init.headers);
    this._body = body === undefined ? null : body;
    this.bodyUsed = false;
    // the client end of a WebSocketPair, sent with status 101
    this.webSocket = init.webSocket === undefined ? null : init.webSocket;
    if (typeof body === 'string' && !this.headers.has('content-type')) {
      this.headers.set('content-type', 'text/plain;charset=UTF-8');
    }
  }
  Object.defineProperty(Response.prototype, 'ok', {
    get: function () { return this.status >= 200 && this.status < 300; },
  });
  Response.prototype.text = BodyMixin.text;
  Response.prototype.json = BodyMixin.json;
  Response.prototype.arrayBuffer = BodyMixin.arrayBuffer;
  Response.json = function (data, init) {
    var r = new Response(JSON.stringify(data), init);
    r.headers.set('content-type', 'application/json');
    return r;
  };
  g.Response = Response;

  function Request(input, init) {
    init = init || {};
    if (input instanceof Request) {
      this.url = input.url;
      this.method = input.method;
      this.headers = new Headers(input.headers);
      this._body = input._body;
    } else {
      this.url = String(input);
      this.method = 'GET';
      this.headers = new Headers();
      this._body = null;
    }
    if (init.method !== undefined) this.method = String(init.method).toUpperCase();
    if (init.headers !== undefined) this.headers = new Headers(init.headers);
    if (init.body !== undefined) this._body = init.body;
    this.bodyUsed = false;
  }
  Request.prototype.text = BodyMixin.text;
  Request.prototype.json = BodyMixin.json;
  Request.prototype.arrayBuffer = BodyMixin.arrayBuffer;
  g.Request = Request;

  // --------------------------------------------------- lazily loaded parts

  // URL, fetch and crypto are compiled the first time a handler touches them
  // (src/prelude/*.js), so requests that don't use them don't pay to parse them.
  // ISERE_JS_LAZY=0 loads them all up front.
  // open server-side WebSockets by id (src/prelude/websocket.js)
  var sockets = {};
  var shared = { toBytes: toBytes, DOMException: DOMException, sockets: sockets };

  function lazy(part, names) {
    var loaded = null;
    function load() {
      if (loaded === null) loaded = native.part(part)(g, native, shared);
      return loaded;
    }
    names.forEach(function (name) {
      var define = function (v) {
        Object.defineProperty(g, name, { value: v, writable: true, configurable: true, enumerable: false });
      };
      Object.defineProperty(g, name, {
        configurable: true,
        enumerable: false,
        get: function () { var v = load()[name]; define(v); return v; },
        set: define,
      });
      if (!native.lazy) define(load()[name]);
    });
  }

  lazy('url', ['URL', 'URLSearchParams']);
  lazy('fetch', ['fetch']);
  lazy('crypto', ['crypto', 'CryptoKey']);
  lazy('websocket', ['WebSocketPair', 'WebSocket', 'MessageEvent', 'CloseEvent']);

  // ------------------------------------------------- calibration (criterion 6)

  g.isere = {
    // busy-loops for `ms` milliseconds of wall time
    spin: function (ms) { native.spin(Number(ms)); },
    // allocates and frees `bytes` through the engine's allocator
    alloc: function (bytes) { native.alloc(Number(bytes)); },
    // a file of the app (anything but its .js modules and config.json, by its path in the
    // app directory: "dict.bin", ".well-known/jwks.json"), or null. It stays in flash: read(offset, length) copies just that slice into a Uint8Array, and
    // text(offset, length) decodes it as UTF-8, so large tables need not live in the JS heap.
    asset: function (name) {
      name = String(name);
      var size = native.assetSize(name);
      if (size < 0) return null;
      return {
        name: name,
        byteLength: size,
        read: function (offset, length) {
          offset = offset === undefined ? 0 : Number(offset);
          length = length === undefined ? size - offset : Number(length);
          return native.assetRead(name, offset, length);
        },
        text: function (offset, length) { return native.utf8Decode(this.read(offset, length)); },
      };
    },
  };

  // connect() for 'isere:sockets' (src/engine.c, isere_js_builtin_module), built the
  // first time an app imports it (src/prelude/sockets.js)
  var socketsPart = null;
  Object.defineProperty(g.isere, '_sockets', {
    value: function () {
      if (socketsPart === null) socketsPart = native.part('sockets')(g, native, shared);
      return socketsPart;
    },
  });

  // the C part of isère's Postgres client (include/pg.h), for lib/postgres.js
  Object.defineProperty(g.isere, '_pg', { value: native.pg });

  // --------------------------------------------------------------- dispatch

  var modules = [];

  function sendError(id, err) {
    console.error('handler failed:', err);
    native.respond(id, 500, ['content-type', 'text/plain'], 'internal error\n');
  }

  function validStatus(status) {
    if (typeof status === 'number' && status % 1 === 0 && status >= 100 && status <= 599) return status;
    console.error('invalid status code', status);
    return 500;
  }

  function send(id, res) {
    var flat = [];
    var status, body;
    if (res instanceof Response) {
      status = validStatus(res.status);
      res.headers.forEach(function (v, k) { flat.push(k, v); });
      if (res.webSocket) {
        if (status !== 101) throw new TypeError('a Response with a webSocket must have status 101');
        res.webSocket._respond(id, flat);
        return;
      }
      if (status === 101) throw new TypeError('status 101 needs a webSocket: the client end of a WebSocketPair');
      body = res._body;
    } else if (typeof res === 'string') {
      status = 200;
      flat.push('content-type', 'text/plain;charset=UTF-8');
      body = res;
    } else {
      throw new TypeError('the handler returned neither a Response nor a string');
    }

    if (body === null || body === undefined) body = undefined;
    else if (typeof body !== 'string') {
      body = (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) ? toBytes(body) : String(body);
    }
    native.respond(id, status, flat, body);
  }

  var ctx = {
    waitUntil: function (p) { Promise.resolve(p).then(undefined, function (e) { console.error(e); }); },
    passThroughOnException: function () {},
  };

  g.__isere_register = function (index, ns) {
    modules[index] = ns;
  };

  // names and values come lower-cased and merged from C (isere_js_request_headers), so
  // they become the Headers as they are; the body stays in C until it is read. Building
  // the request this way, rather than through append() and new Request(), saves ~7 ms
  // a request on a board.
  g.__isere_dispatch = function (index, id, method, path, query, names, values, bodyLength) {
    var ns = modules[index];
    var result;
    try {
      var headers = Object.create(Headers.prototype);
      headers._names = names;
      headers._values = values;
      var host = headers.get('host') || 'localhost';
      var request = Object.create(Request.prototype);
      request.url = 'http://' + host + path + (query ? '?' + query : '');
      request.method = method = method.toUpperCase();
      request.headers = headers;
      request._body = method === 'GET' || method === 'HEAD' || bodyLength === 0 ? null : new PendingBody(id);
      request.bodyUsed = false;
      if (!ns || !ns['default'] || typeof ns['default'].fetch !== 'function') {
        throw new Error('index.js does not export default { fetch(request, env, ctx) }');
      }
      result = ns['default'].fetch(request, env, ctx);
    } catch (e) {
      sendError(id, e);
      return;
    }
    Promise.resolve(result).then(function (res) {
      try { send(id, res); } catch (e) { sendError(id, e); }
    }, function (err) { sendError(id, err); });
  };

  // a cron's run, from the binding's js_vm_scheduled() (src/prelude/scheduled.js)
  var scheduled = null;
  g.__isere_dispatch.scheduled = function (index, id, cron, time) {
    if (scheduled === null) scheduled = native.part('scheduled')(g, native, shared);
    var ns = modules[index];
    scheduled(ns && ns['default'], id, cron, time, env);
  };

  // a socket event, from the binding's js_vm_ws_event()
  g.__isere_dispatch.ws = function (id, type, data, code) {
    var ws = sockets[id];
    if (ws) ws._event(type, data, code);
  };
})(__isere);
