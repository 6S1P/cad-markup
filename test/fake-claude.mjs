// Stands in for Claude Code in the smoke test. Speaks the same stream-json protocol as
// `claude -p --input-format stream-json --output-format stream-json`: echoes messages back
// as streamed text, and asks for permission (control_request) when told "tool please".
// Logs its arguments to FAKE_CLAUDE_LOG so the test can check how it was started.
import fs from 'node:fs';
import readline from 'node:readline';

const args = process.argv.slice(2);
if (process.env.FAKE_CLAUDE_LOG) fs.appendFileSync(process.env.FAKE_CLAUDE_LOG, JSON.stringify({ args, cwd: process.cwd(), chatId: process.env.CAD_MARKUP_CHAT_ID }) + '\n');
// `claude auth login`: print the sign-in URL, then take a pasted code ("good" signs in).
const AUTHED = (process.env.FAKE_CLAUDE_LOG || 'fake-claude') + '.authed';
if (args[0] === 'auth' && args[1] === 'login') {
  process.stdout.write('Opening browser to sign in…\nIf the browser didn\'t open, visit: https://example.test/oauth?x=1\nPaste code here if prompted > ');
  readline.createInterface({ input: process.stdin }).once('line', (code) => {
    if (code.trim() === 'good') { fs.writeFileSync(AUTHED, '1'); process.exit(0); }
    process.stderr.write('Invalid code\n'); process.exit(1);
  });
} else chat();

function chat() {
const sid = args[args.indexOf('--session-id') + 1] || args[args.indexOf('--resume') + 1];
const out = (o) => process.stdout.write(JSON.stringify(o) + '\n');
const result = (subtype = 'success') => out({ type: 'result', subtype, is_error: subtype !== 'success', session_id: sid });
const say = (text) => {
  out({ type: 'stream_event', event: { type: 'message_start', message: { id: 'm1' } } });
  const half = Math.ceil(text.length / 2);
  for (const part of [text.slice(0, half), text.slice(half)]) out({ type: 'stream_event', event: { type: 'content_block_delta', index: 0, delta: { type: 'text_delta', text: part } } });
  out({ type: 'assistant', message: { id: 'm1', role: 'assistant', content: [{ type: 'text', text }] } });
};

out({ type: 'system', subtype: 'init', session_id: sid, cwd: process.cwd() });
const rl = readline.createInterface({ input: process.stdin });
rl.on('line', (line) => {
  const j = JSON.parse(line);
  if (j.type === 'user') {
    const text = j.message.content.filter(c => c.type === 'text').map(c => c.text).join(' ');
    if (text.includes('login please') && !fs.existsSync(AUTHED)) {
      out({ type: 'assistant', message: { id: 'm0', role: 'assistant', content: [{ type: 'text', text: 'Failed to authenticate: OAuth session expired and could not be refreshed' }] } });
      result('error_during_execution');
    } else if (text.includes('tool please')) {
      out({ type: 'control_request', request_id: 'perm-1', request: { subtype: 'can_use_tool', tool_name: 'Bash', input: { command: 'echo hi' } } });
    } else {
      say(`Echo: ${text}`);
      result();
    }
  } else if (j.type === 'control_response') {
    const allowed = j.response.response.behavior === 'allow';
    out({ type: 'assistant', message: { id: 'm2', role: 'assistant', content: [{ type: 'tool_use', id: 'tu1', name: 'Bash', input: { command: 'echo hi' } }] } });
    out({ type: 'user', message: { role: 'user', content: [{ type: 'tool_result', tool_use_id: 'tu1', is_error: !allowed, content: allowed ? 'hi' : 'denied by the user' }] } });
    say(allowed ? 'allowed' : 'denied');
    result();
  } else if (j.type === 'control_request' && j.request.subtype === 'interrupt') {
    result('error_during_execution');
  }
});
rl.on('close', () => process.exit(0));
}
