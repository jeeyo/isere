// A throwaway CA and a server certificate it signed, for TLS tests (needs the openssl CLI).
// The certificate is for localhost and 127.0.0.1, and for `extraIp` when given (an address
// of this machine a board reaches it at); `names` replaces localhost and 127.0.0.1 (DNS names). The server under test trusts it through
// ISERE_CA_FILE=<ca> on Linux or a firmware build with the same CA embedded.
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';

export function testCertificates({ extraIp, names, dir = mkdtempSync(path.join(tmpdir(), 'isere-tls-')) } = {}) {
  const run = (args) => execFileSync('openssl', args, { cwd: dir, stdio: 'ignore' });
  run(['req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-days', '2',
    '-subj', '/CN=isere test CA', '-keyout', 'ca.key', '-out', 'ca.pem']);
  run(['req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-subj', '/CN=localhost',
    '-keyout', 'server.key', '-out', 'server.csr']);
  const sans = names ? names.map((n) => `DNS:${n}`) : ['DNS:localhost', 'IP:127.0.0.1'];
  if (extraIp && /^[0-9.]+$/.test(extraIp)) sans.push(`IP:${extraIp}`);
  writeFileSync(path.join(dir, 'ext.cnf'), `subjectAltName=${sans.join(',')}\n`);
  run(['x509', '-req', '-in', 'server.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-CAcreateserial',
    '-days', '2', '-extfile', 'ext.cnf', '-out', 'server.pem']);
  return readTestCertificates(dir);
}

export function readTestCertificates(dir) {
  return {
    ca: path.join(dir, 'ca.pem'),
    key: readFileSync(path.join(dir, 'server.key')),
    cert: readFileSync(path.join(dir, 'server.pem')),
  };
}
