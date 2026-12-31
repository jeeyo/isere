// Each run does what the test last asked for with POST /job (the default is to note itself),
// and GET /log tells what ran. Times are how tests tell runs apart.
let log = []
let job = 'note'
let release

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms))

const jobs = {
  note() {},
  async slow() { await sleep(700) },
  initialStretch() { isere.spin(350) },
  async wait(controller, env, ctx) {
    ctx.waitUntil(sleep(100).then(() => {
      log.push('first')
      ctx.waitUntil(sleep(100).then(() => { log.push('second') }))
    }))
  },
  throws() { throw new Error('thrown') },
  async rejects() { throw new Error('rejected') },
  async waitRejects(controller, env, ctx) { ctx.waitUntil(Promise.reject(new Error('in the background'))) },
  busy() { for (;;) { /* until isère stops it */ } },
  async busyLater() { await sleep(50); for (;;) { /* the same, in a later stretch */ } },
  never() { return new Promise(() => {}) },
  async stretches() {
    // longer in all than one stretch may take
    for (let i = 0; i < 4; i++) { await sleep(1); isere.spin(400) }
  },
  async fetch() {
    const res = await fetch('http://127.0.0.1:' + port + '/job')
    log.push(await res.text())
  },
  async shared() {
    const signal = new Promise((resolve) => { release = resolve })
    await signal
    await signal.then(() => sleep(40))
    log.push('cron finished')
  },
  memory() { const all = []; for (;;) all.push(new Array(1000).fill(all.length)) },
  leftover() { setTimeout(() => { log.push('leftover') }, 200) },
}
let port = 8080

export default {
  async fetch(request) {
    const url = new URL(request.url)
    if (url.pathname === '/release') {
      const resolve = release
      release = undefined
      resolve()
      return new Response('released')
    }
    if (request.method === 'POST') {
      job = url.searchParams.get('job')
      port = url.port
      log = []
      return new Response('ok')
    }
    return url.pathname === '/job' ? new Response(job) : Response.json(log)
  },

  scheduled(controller, env, ctx) {
    if (job !== 'leftover' || log.length === 0) {
      log.push([controller.cron, controller.scheduledTime, controller.type, env.greeting])
    }
    return jobs[job](controller, env, ctx)
  },
}
