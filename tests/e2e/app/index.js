// isère's test app, laid over examples/jwks/app: this index.js replaces the example's, so it
// serves the example's /verify as well as the test endpoints. Each endpoint is a module of
// its own, imported here and called like any other function.
import * as hello from './hello.js'
import * as verify from './verify.js'
import * as calibrate from './calibrate.js'
import * as echo from './t_echo.js'
import * as state from './t_state.js'
import * as throwSync from './t_throw.js'
import * as throwAsync from './t_throw_async.js'
import * as nulBody from './t_nul_body.js'
import * as nonstringHeader from './t_nonstring_header.js'
import * as badHeader from './t_bad_header.js'
import * as manyHeaders from './t_many_headers.js'
import * as weirdStatus from './t_weird_status.js'
import * as bigBody from './t_big_body.js'
import * as binaryBody from './t_binary_body.js'
import * as allocHeavy from './t_alloc_heavy.js'
import * as timerFires from './t_timer_fires.js'
import * as timersPending from './t_timers_pending.js'
import * as interval from './t_interval.js'
import * as promisePending from './t_promise_pending.js'
import * as rejectionUnhandled from './t_rejection_unhandled.js'
import * as slow from './t_slow.js'
import * as never from './t_never.js'
import * as busyLoop from './t_busy_loop.js'
import * as spin from './t_spin.js'
import * as awaitLoop from './t_await_loop.js'
import * as recursion from './t_recursion.js'
import * as fetchTest from './t_fetch.js'
import * as fetchPending from './t_fetch_pending.js'
import * as cryptoTest from './t_crypto.js'
import * as subtle from './t_subtle.js'
import * as urlTest from './t_url.js'
import * as socketTest from './t_socket.js'
import * as globals from './t_globals.js'
import * as asset from './t_asset.js'
import * as ws from './t_ws.js'

// path -> [module, methods ('*' for any)]
const endpoints = {
  '/': [hello, 'GET'],
  '/verify': [verify, 'GET'],
  '/__calibrate/noop': [calibrate, 'GET'],
  '/__calibrate/cpu': [calibrate, 'GET'],
  '/__calibrate/alloc': [calibrate, 'GET'],
  '/__calibrate/sleep': [calibrate, 'GET'],
  '/__test/echo': [echo, '*'],
  '/__test/state': [state, 'GET'],
  '/__test/throw': [throwSync, 'GET'],
  '/__test/throw-async': [throwAsync, 'GET'],
  '/__test/nul-body': [nulBody, 'GET'],
  '/__test/nonstring-header': [nonstringHeader, 'GET'],
  '/__test/bad-header': [badHeader, 'GET'],
  '/__test/many-headers': [manyHeaders, 'GET'],
  '/__test/weird-status': [weirdStatus, 'GET'],
  '/__test/big-body': [bigBody, 'GET'],
  '/__test/binary-body': [binaryBody, 'GET'],
  '/__test/alloc-heavy': [allocHeavy, 'GET'],
  '/__test/timer-fires': [timerFires, 'GET'],
  '/__test/timers-pending': [timersPending, 'GET'],
  '/__test/interval': [interval, 'GET'],
  '/__test/promise-pending': [promisePending, 'GET'],
  '/__test/rejection-unhandled': [rejectionUnhandled, 'GET'],
  '/__test/slow': [slow, 'GET'],
  '/__test/never': [never, 'GET'],
  '/__test/busy-loop': [busyLoop, 'GET'],
  '/__test/spin': [spin, 'GET'],
  '/__test/await-loop': [awaitLoop, 'GET'],
  '/__test/recursion': [recursion, 'GET'],
  '/__test/fetch': [fetchTest, '*'],
  '/__test/fetch-pending': [fetchPending, 'GET'],
  '/__test/crypto': [cryptoTest, 'GET'],
  '/__test/subtle': [subtle, 'POST'],
  '/__test/url': [urlTest, 'GET'],
  '/__test/socket': [socketTest, 'GET'],
  '/__test/globals': [globals, 'GET'],
  '/__test/asset': [asset, 'GET'],
  '/__test/ws': [ws, 'GET'],
}

export default {
  fetch(request, env, ctx) {
    const endpoint = endpoints[new URL(request.url).pathname]
    if (endpoint === undefined) {
      return new Response('not found\n', { status: 404 })
    }
    const [module, methods] = endpoint
    if (methods !== '*' && request.method !== methods && !(request.method === 'HEAD' && methods === 'GET')) {
      return new Response('method not allowed\n', { status: 405, headers: { allow: 'GET, HEAD' } })
    }
    return module.default.fetch(request, env, ctx)
  },
}
