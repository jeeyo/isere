// A body with a NUL in it. isère used to strdup() it, sending heap memory after the NUL.
export default {
  fetch: () => new Response('A' + String.fromCharCode(0) + 'B'.repeat(200), { headers: { 'Content-Type': 'text/plain' } }),
}
