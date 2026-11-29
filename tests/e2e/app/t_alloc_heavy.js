// Allocates a few MB of short-lived objects.
export default {
  fetch() {
    const junk = []
    for (let i = 0; i < 20000; i++) junk.push({ i, s: 'x'.repeat(64) })
    return new Response('allocated ' + junk.length)
  },
}
