// URL and URLSearchParams, part of isère's prelude, compiled the first time a handler touches it.
// See src/prelude.js: `g` is the global object, `native` the engine's natives,
// `shared` helpers from the core prelude.
(function (g, native, shared) {
  'use strict';

  var toBytes = shared.toBytes;
  var DOMException = shared.DOMException;

  // -------------------------------------------------------------------- URL

  function decode(s) {
    try { return decodeURIComponent(s.replace(/\+/g, ' ')); } catch (e) { return s; }
  }

  function URLSearchParams(init) {
    this._pairs = [];
    var s = init === undefined || init === null ? '' : String(init);
    if (s[0] === '?') s = s.slice(1);
    var parts = s ? s.split('&') : [];
    for (var i = 0; i < parts.length; i++) {
      if (!parts[i]) continue;
      var eq = parts[i].indexOf('=');
      this._pairs.push(eq < 0 ? [decode(parts[i]), ''] : [decode(parts[i].slice(0, eq)), decode(parts[i].slice(eq + 1))]);
    }
  }
  URLSearchParams.prototype.get = function (name) {
    for (var i = 0; i < this._pairs.length; i++) if (this._pairs[i][0] === name) return this._pairs[i][1];
    return null;
  };
  URLSearchParams.prototype.getAll = function (name) {
    var out = [];
    for (var i = 0; i < this._pairs.length; i++) if (this._pairs[i][0] === name) out.push(this._pairs[i][1]);
    return out;
  };
  URLSearchParams.prototype.has = function (name) { return this.get(name) !== null; };
  URLSearchParams.prototype.toString = function () {
    return this._pairs.map(function (p) { return encodeURIComponent(p[0]) + '=' + encodeURIComponent(p[1]); }).join('&');
  };

  // Split in C (isere_js_url_split): a regex costs ~2 ms a URL on a board. The parts
  // derived from others are getters, so a handler that reads only pathname doesn't pay
  // for searchParams, origin or href.
  function URL(url, base) {
    url = String(url);
    var p = native.urlSplit(url);
    if (p === null && base !== undefined) {
      var b = new URL(base);
      if (url[0] === '/') return new URL(b.origin + url);
      return new URL(b.origin + b.pathname.replace(/[^/]*$/, '') + url);
    }
    if (p === null) throw new TypeError('Invalid URL: ' + url);
    this.protocol = p[0];
    this.host = p[1];
    this.pathname = p[2] || '/';
    this.search = p[3] === '?' ? '' : p[3];
    this.hash = p[4];
  }
  function getter(name, fn) {
    Object.defineProperty(URL.prototype, name, { get: fn, configurable: true, enumerable: true });
  }
  getter('hostname', function () {
    var colon = this.host.lastIndexOf(':');
    return colon >= 0 ? this.host.slice(0, colon) : this.host;
  });
  getter('port', function () {
    var colon = this.host.lastIndexOf(':');
    return colon >= 0 ? this.host.slice(colon + 1) : '';
  });
  getter('origin', function () { return this.protocol + '//' + this.host; });
  getter('href', function () { return this.protocol + '//' + this.host + this.pathname + this.search + this.hash; });
  getter('searchParams', function () {
    if (this._params === undefined || this._paramsFrom !== this.search) {
      this._params = new URLSearchParams(this.search);
      this._paramsFrom = this.search;
    }
    return this._params;
  });
  URL.prototype.toString = function () { return this.href; };
  URL.prototype.toJSON = function () { return this.href; };
  URL.canParse = function (url, base) {
    try { new URL(url, base); return true; } catch (e) { return false; }
  };

  return { URL: URL, URLSearchParams: URLSearchParams };
})
