// Each run tells the test when it starts and ends (env.recorder, env.node come from the test)
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms))

export default {
  fetch() { return new Response('ok') },

  async scheduled(controller, env) {
    const tell = (what) => fetch(env.recorder + '/' + what, {
      method: 'POST',
      body: JSON.stringify({ node: env.node, cron: controller.cron, time: controller.scheduledTime }),
    })
    await tell('start')
    await sleep(env.takes)
    await tell('end')
  },
}
