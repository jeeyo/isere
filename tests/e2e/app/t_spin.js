// Stays in C for ?ms=, where no deadline can interrupt it: to the watchdog, a hang.
export default {
  fetch(request) {
    isere.spin(Number(new URL(request.url).searchParams.get('ms')))
    return new Response('done\n')
  },
}
