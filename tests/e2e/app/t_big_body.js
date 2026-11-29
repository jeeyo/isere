export default {
  fetch: () => new Response('Z'.repeat(64 * 1024), { headers: { 'Content-Type': 'text/plain' } }),
}
