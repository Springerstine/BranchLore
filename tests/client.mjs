import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { cpSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

const temp = mkdtempSync(join(tmpdir(), 'branchlore-'));
try {
  const root = join(temp, 'sample');
  cpSync(fileURLToPath(new URL('fixtures/registry', import.meta.url)), root, { recursive: true });
  function exchange(name, args) {
    const input = [
      { id: 'start', method: 'initialize', params: { protocolVersion: '2025-06-18',
        clientInfo: { name: 'node-fixture', version: '1' }, capabilities: {} } },
      { method: 'notifications/initialized' },
      { id: 'tools', method: 'tools/list' },
      { id: 'test', method: 'tools/call', params: { name, arguments: args } },
    ].map(message => JSON.stringify({ jsonrpc: '2.0', ...message })).join('\n') + '\n';
    const result = spawnSync(process.argv[2], ['mcp', '--root', root, '--state-dir', join(temp, 'state')],
      { input, encoding: 'utf8', timeout: 10000 });
    assert.equal(result.status, 0, result.stderr);
    const replies = result.stdout.trim().split('\n').map(line => JSON.parse(line));
    assert.deepEqual(replies.map(r => r.id), ['start', 'tools', 'test']);
    assert.deepEqual(replies[1].result.tools.map(t => t.name).sort(), ['context', 'expand', 'propose']);
    return replies[2];
  }
  const budget = { bytes: 4096 };
  const read = response => JSON.parse(response.result.content[0].text).evidence;
  const spans = read(exchange('context', { task: 'stale', budget }));
  assert.equal(spans[0].start, 2);
  assert.deepEqual(read(exchange('expand', { handles: [spans[0].handle], budget })), spans);
  assert.equal(exchange('review', { action: 'approve' }).error.code, -32602);
} finally {
  rmSync(temp, { recursive: true });
}
