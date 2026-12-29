// Outbound TCP (src/prelude/sockets.js).

declare module 'isere:sockets' {
  export interface SocketAddress {
    hostname: string
    port: number
  }

  export interface SocketOptions {
    /**
     * `"off"` (the default); `"on"`, TLS from the start; or `"starttls"`, plain until
     * `startTls()`. Certificates are verified as for HTTPS `fetch`.
     */
    secureTransport?: 'off' | 'on' | 'starttls'
  }

  export interface StartTlsOptions {
    /** The name the certificate has to be for; the hostname connected to unless given. */
    expectedServerHostname?: string
    /** `false` verifies only that the CA bundle signed the certificate, not its name. */
    checkHostname?: boolean
  }

  export interface SocketReader {
    readonly closed: Promise<void>
    read(): Promise<{ value: Uint8Array<ArrayBuffer>; done: false } | { value: undefined; done: true }>
    /** Closes the socket. */
    cancel(): Promise<void>
    releaseLock(): void
  }

  export interface SocketWriter {
    readonly ready: Promise<void>
    readonly closed: Promise<void>
    write(chunk: string | BufferSource): Promise<void>
    /** Closes the whole socket once what was written has gone out. */
    close(): Promise<void>
    releaseLock(): void
  }

  export interface Socket {
    readonly opened: Promise<{ remoteAddress: string }>
    readonly closed: Promise<void>
    /** Only `getReader()`: isère has no streams. */
    readonly readable: { getReader(): SocketReader }
    /** Only `getWriter()`: isère has no streams. */
    readonly writable: { getWriter(): SocketWriter }
    /**
     * TLS over this connection, as a new socket; this one can't be used afterwards. Needs
     * `secureTransport: "starttls"` and an open socket with no read or write in progress.
     */
    startTls(options?: StartTlsOptions): Socket
    close(): Promise<void>
  }

  /** Opens a TCP connection. It is closed when the request that opened it has responded. */
  export function connect(address: string | SocketAddress, options?: SocketOptions): Socket

  /**
   * Keeps an idle open socket for a later request's `unpark(key)`. It is closed after
   * `idleMs` (5 minutes unless given, 0 for never), if the peer sends or closes, or when
   * another is parked under the key.
   */
  export function park(socket: Socket, key: string, options?: { idleMs?: number }): void

  /** The socket parked under `key`, now this request's, or `null`. */
  export function unpark(key: string): Socket | null
}
