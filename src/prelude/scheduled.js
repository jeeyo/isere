// Calls index.js's scheduled() for a cron and tells C when it is over: once what it returned
// and everything given to ctx.waitUntil() have settled.
(function (g, native, shared) {
  'use strict';

  return function (handler, id, cron, time, env) {
    var waiting = [];
    var ok = true;

    function failed(e) {
      ok = false;
      console.error('scheduled() failed for "' + cron + '":', e);
    }

    // waitUntil() can still be called while an earlier promise is waited for
    function next() {
      if (waiting.length > 0) waiting.shift().then(next);
      else native.runEnded(id, ok);
    }

    var controller = { cron: cron, scheduledTime: time, type: 'scheduled', noRetry: function () {} };
    var ctx = {
      waitUntil: function (p) { waiting.push(Promise.resolve(p).then(undefined, failed)); },
      passThroughOnException: function () {},
    };
    var result;
    try {
      if (!handler || typeof handler.scheduled !== 'function') {
        throw new Error('index.js does not export default { scheduled(controller, env, ctx) }');
      }
      result = handler.scheduled(controller, env, ctx);
    } catch (e) {
      failed(e);
    }
    Promise.resolve(result).then(undefined, failed).then(next);
  };
})
