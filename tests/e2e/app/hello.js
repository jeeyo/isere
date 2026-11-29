// GET / : the smallest JS endpoint.
export default {
  fetch: () => new Response('hello from isère\n', { headers: { 'Content-Type': 'text/plain' } }),
}
