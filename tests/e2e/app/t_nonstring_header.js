export default {
  fetch: () => new Response('nonstring header', {
    headers: { 'Content-Type': 'text/plain', 'X-Number': 42, 'X-Object': { a: 1 }, 'X-Null': null, 'X-Undefined': undefined },
  }),
}
