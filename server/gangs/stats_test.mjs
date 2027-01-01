// Gang statistics and TrueSkill tests (node stats_test.mjs), all with made-up players.
import worker, { BitWriter, BitReader, frame, splitFrames } from './worker.js';
import { rate, placeTeams, skillLevel } from './skill.js';
import { makeD1 } from './d1shim.mjs';
const env = { DB: makeD1() };
let fails = 0;
const check = (c, m) => { if (!c) { fails++; console.log('FAIL', m); } else console.log('ok  ', m); };
const sql = (s, ...a) => env.DB.prepare(s).bind(...a).run();
const MAX64 = 0x7fffffffffffffffn;
const show = (v) => JSON.stringify(v, (k, x) => (typeof x === 'bigint' ? String(x) : x));

// ---- gang statistics
const req = (svc, task, args = (w) => w) => {
  const w = new BitWriter(true); w.u8(1).u8(0).u8(task).u8(0); args(w); w.bits(0, 32);
  return frame(svc, w.bytes());
};
function login(xuid, name) {
  const t = new Uint8Array(128);
  let x = BigInt('0x' + xuid);
  for (let i = 0; i < 8; i++) { t[25 + i] = Number(x & 0xffn); x >>= 8n; }
  t.set(new TextEncoder().encode(name), 33);
  const w = new BitWriter(false); w.bits(325, 32); for (const c of t) w.bits(c, 8);
  return frame(7, w.bytes());
}
const player = (n, name) => ({ x: `00090000000000${n.toString(16).padStart(2, '0')}`, s: n.toString(16).padStart(32, '0'), k: n.toString(16).padStart(40, '0'), name });
async function dw(p, frames) {
  const res = await worker.fetch(new Request('https://x/dw', { method: 'POST', body: Buffer.concat(frames.map((f) => Buffer.from(f))),
    headers: { 'x-sr-session': p.s, 'x-sr-key': p.k } }), env);
  return res.status === 200 ? splitFrames(new Uint8Array(await res.arrayBuffer())) : [];
}
// Reads an answer the way the game does (826B9BC8, 82358700 and the row readers).
function answer(f, board) {
  const r = new BitReader(f.payload);
  r.u8(); r.u8();
  const o = { err: r.u32(), task: r.u8(), rows: [] };
  if (o.err || o.task < 3) return o;
  const n = r.u32();
  if (n) o.total = r.u32();
  for (let i = 0; i < n; i++) {
    const x = { team: r.u64(), rating: r.i64(), rank: r.u64(), name: r.str() };
    if (board === 2) { x.wins = r.i32(); x.losses = r.u32(); } else { x.cash = r.i64(); x.members = r.u32(); }
    o.rows.push(x);
  }
  if (r.left() < 0 || r.left() >= 8) throw new Error(`${r.left()} bits left over`);
  return o;
}
const ask = async (p, task, args, board) => answer((await dw(p, [req(4, task, args)]))[0], board);
const result = (p, team, wins, losses) => ask(p, 1, (w) => w.u8(1).i32(2).u64(team).i64(MAX64).i32(wins).u32(losses));
const cash = (p, team, v) => ask(p, 1, (w) => w.u8(1).i32(3).u64(team).i64(MAX64).i64(v).u32(0x7fffffff));
const one = (p, board, team) => ask(p, 3, (w) => w.i32(board).u64(team), board);
const page = (p, board, team, first, rows = 7) => ask(p, 5, (w) => w.i32(board).u64(team).u64(first).i64(rows), board);
const later = (s = 100) => sql('UPDATE stats SET updated = updated - ?', s);

const gat = player(1, 'Johnny'), lin = player(2, 'Lin'), dex = player(3, 'Dex'), out = player(4, 'Nobody');
const teamOf = {};
for (const [p, gang] of [[gat, 'Saints'], [lin, 'Rollerz'], [dex, 'Carnales'], [out, '']]) {
  await dw(p, [login(p.x, p.name)]);
  if (!gang) continue;
  const r = new BitReader((await dw(p, [req(3, 1, (w) => w.str(gang))]))[0].payload);
  r.u8(); r.u8(); r.u32(); r.u8(); teamOf[gang] = r.u64();
}
const { Saints, Rollerz, Carnales } = teamOf;

// the request bytes are the game's (captured): board 2, from rank 1, 7 rows
const captured = new BitReader(splitFrames(req(4, 5, (w) => w.i32(2).u64(0).u64(1).i64(7)))[0].payload);
for (let i = 0; i < 4; i++) captured.u8();
check(show([captured.any(), captured.any(), captured.any(), captured.any()]) === '[{"t":7,"v":2},{"t":10,"v":"0"},{"t":10,"v":"1"},{"t":9,"v":"7"}]', 'page request has the types seen from the game');

let a = await page(gat, 2, 0n, 1n);
check(a.err === 0 && a.rows.length === 0, 'no gang matches yet: an empty board');
a = await one(gat, 3, Saints);
check(a.err === 0 && a.rows.length === 0, 'no cash yet: nothing to show');
check((await result(gat, Saints, 1, 0)).err === 0, 'a win is taken');
await result(gat, Saints, 1, 0);
a = await one(gat, 2, Saints);
check(a.rows.length === 1 && a.rows[0].wins === 1 && a.rows[0].losses === 0 && a.rows[0].name === 'Saints', 'the same win sent twice counts once: ' + show(a.rows));
later();
await result(gat, Saints, 0, 1);
a = await one(gat, 2, Saints);
check(a.rows[0].wins === 1 && a.rows[0].losses === 1, 'a loss is added');
check((await result(out, Saints, 1, 0)).err !== 0, 'not a member: refused');
check((await result(lin, Saints, 1, 0)).err !== 0, 'member of another gang: refused');
later();
check((await result(gat, Saints, 50, 0)).err !== 0 && (await result(gat, Saints, 1, 1)).err !== 0, 'impossible results refused');
a = await one(gat, 2, Saints);
check(a.rows[0].wins === 1, 'refused writes change nothing');

await sql('UPDATE teams SET wins = 6, losses = 4 WHERE id = ?', Number(Saints));
await sql('UPDATE teams SET wins = 9, losses = 3 WHERE id = ?', Number(Rollerz));
await sql('UPDATE teams SET wins = 9, losses = 0 WHERE id = ?', Number(Carnales));
a = await page(gat, 2, 0n, 1n);
check(a.total === 3 && a.rows.map((x) => x.name).join() === 'Rollerz,Saints,Carnales' && a.rows.map((x) => Number(x.rank)).join() === '1,2,3',
      'wins board: most wins first, gangs under 10 matches (N/R in the game) last: ' + show(a.rows.map((x) => [x.name, x.wins, x.losses])));
a = await page(gat, 2, 0n, 2n, 1);
check(a.rows.length === 1 && a.rows[0].name === 'Saints' && a.total === 3, 'a page from rank 2');

check((await cash(gat, Saints, 45n)).err === 0, 'cash is taken');
await cash(gat, Saints, 45n);
a = await one(gat, 3, Saints);
check(a.rows[0].cash === 45n && a.rows[0].members === 1, 'cash once, with the real member count: ' + show(a.rows));
await sql('INSERT INTO members (team_id, xuid, role, joined) VALUES (?, ?, 0, 0)', Number(Saints), out.x);
await cash(out, Saints, 15n);
a = await one(gat, 3, Saints);
check(a.rows[0].cash === 60n && a.rows[0].members === 2, 'another member adds theirs at once');
later();
check((await cash(gat, Saints, -5n)).err !== 0 && (await cash(gat, Saints, 99999999n)).err !== 0, 'impossible cash refused');
check((await cash(lin, Rollerz, 40n)).err === 0, 'second gang earns');
a = await page(gat, 3, 0n, 1n);
check(a.rows.map((x) => x.name).join() === 'Rollerz,Saints', 'cash board goes by cash per member (40 before 60 / 2)');
a = answer((await dw(gat, [req(4, 6, (w) => w.u64(3).i32(3).i32(1).u64(Saints))]))[0], 3);
check(a.err === 0 && a.rows.length === 0, 'rank-again request is answered');
a = await page(gat, 9, 0n, 1n);
check(a.err === 0 && a.rows.length === 0, 'unknown board: empty');

// my gang in the middle of a longer board
for (let i = 0; i < 20; i++) await sql('INSERT INTO teams (name, owner, created, wins, losses) VALUES (?, ?, 0, ?, 1)', `Gang ${i}`, 'x', 100 + i);
a = await page(gat, 2, Saints, -1n);
check(a.total === 23 && a.rows.length === 7 && a.rows.some((x) => x.team === Saints), 'my gang near the end: a full last page with it in');
const mid = (await page(gat, 2, 0n, 10n, 1)).rows[0];
a = await page(gat, 2, mid.team, -1n);
check(a.rows.length === 7 && a.rows[3].team === mid.team && Number(a.rows[0].rank) === 7, 'a gang in the middle: three above, three below');

// ---- the TrueSkill maths, against the published results (mu 25, sigma 25/3)
const std = { beta: 25 / 6, tau: 25 / 300, draw: 0.1 };
const fresh = () => ({ mu: 25, sigma: 25 / 3 });
const near = (r, want, m) => {
  const got = r.flat().map((x) => [x.mu, x.sigma]);
  check(got.length === want.length && got.every((g, i) => Math.abs(g[0] - want[i][0]) < 0.01 && Math.abs(g[1] - want[i][1]) < 0.01), `${m}: ${got.map((g) => g.map((v) => v.toFixed(3)).join('/')).join(' ')}`);
};
near(rate([{ place: 0, players: [fresh()] }, { place: 1, players: [fresh()] }], std), [[29.396, 7.171], [20.604, 7.171]], '1 v 1');
near(rate([{ place: 0, players: [fresh()] }, { place: 0, players: [fresh()] }], std), [[25, 6.458], [25, 6.458]], '1 v 1 draw');
near(rate([{ place: 0, players: [fresh(), fresh()] }, { place: 1, players: [fresh(), fresh()] }], std),
     [[28.108, 7.774], [28.108, 7.774], [21.892, 7.774], [21.892, 7.774]], '2 v 2');
near(rate(Array.from({ length: 8 }, (_, i) => ({ place: i, players: [fresh()] })), std),
     [[36.771, 5.749], [32.242, 5.133], [29.074, 4.943], [26.322, 4.874], [23.678, 4.874], [20.926, 4.943], [17.758, 5.133], [13.229, 5.749]], '8 players, free for all');
check(skillLevel(3, 1) === 0 && skillLevel(6, 0) === 50 && skillLevel(0, 1) === 0 && skillLevel(4.5, 0.5) === 25, 'levels go from 0 to 50');
const R = (x, score, team) => ({ xuid: x, score, team });
check(placeTeams(1, [R('a', 5, 0), R('b', 1, 0), R('c', 4, 1), R('d', 3, 1)]).map((t) => t.xuids.join('')).join() === 'cd,ab', 'team mode: own scores are added up');
check(placeTeams(1, [R('a', 9, 0), R('b', 9, 0), R('e', 9, 0), R('c', 10, 1), R('d', 10, 1)]).map((t) => t.xuids.join('')).join() === 'cd,abe', 'team mode: a score the whole team shares');
check(placeTeams(0, [R('a', 1, 0), R('b', 2, 0)]).length === 2, 'free for all: the team number does not matter');
check([6, 0].every((m) => placeTeams(m, [R('a', 1, 0), R('b', 2, 0), R('c', 3, 0)]).length === 3) &&
  [7, 1, 4, 2].every((m) => placeTeams(m, [R('a', 1, 0), R('b', 2, 0), R('c', 3, 1)]).length === 2), 'which boards are free for all and which are team modes');
check(placeTeams(1, [R('a', 1, 0), R('b', 2, 0)]) === null, 'team mode with one team: not rated');
check(placeTeams(0, [R('a', 2, 0), R('b', 2, 0), R('c', 1, 0)]).map((t) => t.place).join() === '0,0,2', 'equal scores are a draw');

// ---- TrueSkill through the server
const V = 0xffff0000, sid = '00000000000000ab';
async function lb(path, p, body) {
  const res = await worker.fetch(new Request('https://x' + path, { method: 'POST', body, headers: { 'x-sr-xuid': p.x, 'x-sr-key': p.k, 'x-sr-name': p.name } }), env);
  return res.text();
}
const match = (mode, rows, { ranked = 1, modded = 0, id = sid } = {}) =>
  `S 1a ${rows.length - 1} ${ranked} ${modded} ${mode} ${id}\n` + rows.map(([p, score, team]) => `W ${p.x} ${V} 1000800a=${score} 1000800b=${team}`).join('\n') + '\n';
async function skill(p, mode) {
  const line = (await lb('/lb/read', p, `list ${V + mode} ${p.x}\n`)).split('\n')[1].split(' ');
  const c = Object.fromEntries(line.slice(4).filter((x) => x.includes('=')).map((x) => x.split('=')));
  return { rank: +line[2], level: +c['3d'].split('/')[0], games: +c['3e'].split('/')[0], mu: parseFloat(c['3f']), sigma: parseFloat(c['40']), type: c['3f'].split('/')[1] };
}
let s = await skill(gat, 1);
check(s.rank === 0 && s.level === 0 && s.mu === 3 && s.sigma === 1 && s.type === '3', 'new player: the starting rating, unranked');
await lb('/lb/write', gat, match(1, [[gat, 10, 0], [lin, 4, 1]]));
await lb('/lb/write', gat, match(1, [[gat, 10, 0], [lin, 4, 1]]));
s = await skill(gat, 1);
check(s.games === 0, "one player's word alone does not count, however often it is sent");
await lb('/lb/write', lin, match(1, [[gat, 30, 0], [lin, 2, 1]]));
s = await skill(gat, 1);
let t = await skill(lin, 1);
check(s.games === 1 && s.mu > 3.4 && s.rank === 1 && t.games === 1 && t.mu < 2.6 && t.rank === 2, `both games agree who won: rated (${s.mu} / ${t.mu})`);
await lb('/lb/write', lin, match(1, [[gat, 10, 0], [lin, 4, 1]]));
check((await skill(gat, 1)).games === 1, 'a late repeat is not a second match');
check((await skill(gat, 0)).games === 0, 'every mode has its own rating');
await lb('/lb/write', gat, match(2, [[gat, 9, 0], [lin, 4, 1]]));
await lb('/lb/write', lin, match(2, [[gat, 4, 0], [lin, 9, 1]]));
check((await skill(gat, 2)).games === 0, 'games that disagree about the winner: not rated');
for (const o of [{ ranked: 0 }, { modded: 1 }]) for (const p of [gat, lin]) await lb('/lb/write', p, match(4, [[gat, 9, 0], [lin, 4, 1]], o));
check((await skill(gat, 4)).games === 0, 'Player Matches and modded games are not rated');
for (const p of [dex, out]) await lb('/lb/write', p, match(4, [[gat, 9, 0], [lin, 4, 1]]));
check((await skill(gat, 4)).games === 0, 'reports from people who were not in the match are ignored');
for (const p of [gat, lin]) await lb('/lb/write', p, `S 1a 1 1 0\nW ${gat.x} ${V} 1000800a=9 1000800b=0\nW ${lin.x} ${V} 1000800a=1 1000800b=1\n`);
check((await skill(gat, 0)).games === 0, 'older games do not say the mode: ignored without harm');
for (let i = 0; i < 25; i++) {
  await sql('UPDATE skill_reports SET at = at - 200');
  for (const p of [gat, lin, dex]) await lb('/lb/write', p, match(0, [[gat, 9, 0], [lin, 5, 0], [dex, 1, 0]]));
}
s = await skill(gat, 0); t = await skill(dex, 0);
check(s.games === 25 && s.level >= 26 && t.level < 10, `winning 25 matches raises the level: ${s.level}, loser ${t.level}`);
const board = (await lb('/lb/read', gat, `rank 1 10 ${V}\n`)).trim().split('\n');
check(board[0] === `V ${V} 3 3` && board[1].endsWith('Johnny') && board[3].endsWith('Dex'), 'the TrueSkill board of a mode, best first');
console.log(fails ? `${fails} FAILED` : 'ALL PASSED');
