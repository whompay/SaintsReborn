// Leaderboard tests (node lb_test.mjs): writes, aggregation, ranks, ranked-only views, reports, auth.
import worker from './worker.js';
import { makeD1 } from './d1shim.mjs';
const env = { DB: makeD1() };
let fails = 0;
const check = (c, m) => { if (!c) { fails++; console.log('FAIL', m); } else console.log('ok  ', m); };
async function post(path, who, body) {
  const res = await worker.fetch(new Request('https://x' + path, { method: 'POST', body,
    headers: { 'x-sr-xuid': who.x, 'x-sr-key': who.k, 'x-sr-name': who.n } }), env);
  return { status: res.status, text: await res.text() };
}
const parse = (t) => {
  const views = []; let v = null;
  for (const l of t.trim().split('\n')) {
    const p = l.split(' ');
    if (p[0] === 'V') { v = { view: +p[1], total: +p[2], n: +p[3], rows: [] }; views.push(v); }
    else if (p[0] === 'r') { const cols = {}; let i = 4; for (; i < p.length && p[i].includes('='); i++) { const [a, b] = p[i].split('='); const [val, ty] = b.split('/'); cols[parseInt(a, 16)] = +val; if (!(ty === '1' || ty === '2')) throw new Error('no type'); } v.rows.push({ xuid: p[1], rank: +p[2], rating: +p[3], cols, name: p.slice(i).join(' ') }); }
  }
  return views;
};
const A = { x: '0009000000000001', k: '1'.repeat(40), n: 'Playa' };
const B = { x: '0009000000000002', k: '2'.repeat(40), n: 'Johnny Gat' };
const C = { x: '0009000000000003', k: '3'.repeat(40), n: 'Lin' };
const S_PLAYER = 'S a 1 0 0', S_RANKED = 'S 1a 1 1 0', S_RANKED_ALONE = 'S 1a 0 1 0', S_MODDED = 'S a 1 0 1';

// view 2: rating 0x20000011 MP kills (sum), 0x10000014 kills in a row (max)
let r = await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 2 20000011=5 10000012=100 10000014=3`);
check(r.status === 200 && r.text.startsWith('OK 1 0'), 'A writes view 2: ' + r.text.trim());
r = await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 2 20000011=7 10000012=50 10000014=2`);
r = await post('/lb/write', B, `${S_PLAYER}\nW ${B.x} 2 20000011=20 10000014=9`);
r = await post('/lb/write', C, `${S_PLAYER}\nW ${C.x} 2 20000011=1`);
let v = parse((await post('/lb/read', A, 'rank 1 10 2')).text)[0];
check(v.total === 3 && v.rows.length === 3, `rank read: ${v.total} total, ${v.rows.length} rows`);
check(v.rows[0].name === 'Johnny Gat' && v.rows[0].rank === 1 && v.rows[0].rating === 20, 'B first with 20');
const a = v.rows[1];
check(a.xuid === A.x && a.rating === 12 && a.cols[1] === 150 && a.cols[3] === 3 && a.cols[0xfffe] === 12, 'A sums 12 kills, 150 shots, best streak 3: ' + JSON.stringify(a));
v = parse((await post('/lb/read', A, 'rank 2 1 2')).text)[0];
check(v.rows.length === 1 && v.rows[0].rank === 2 && v.rows[0].xuid === A.x, 'page from rank 2');
v = parse((await post('/lb/read', C, `xuid ${C.x} 3 2`)).text)[0];
check(v.rows.length === 2 && v.rows[1].xuid === C.x && v.rows[1].rank === 3, 'around C: ranks ' + v.rows.map((x) => x.rank));
v = parse((await post('/lb/read', C, `xuid 0009000000000099 3 2`)).text)[0];
check(v.rows.length === 0, 'pivot without stats -> no rows');
v = parse((await post('/lb/read', A, `list 2,3 ${A.x} ${C.x} 0009000000000099`)).text);
check(v.length === 2 && v[0].rows.length === 3 && v[1].rows.length === 3, 'list (friends): a row per player in every view');
check(v[0].rows[2].rank === 0 && v[0].rows[2].rating === 0 && v[1].rows[0].rank === 0 && v[1].rows[0].name === 'Playa', 'players without stats: zeros, unranked, named');
v = parse((await post('/lb/read', C, `xuid 0000000000000003 3 2`)).text)[0];
check(v.rows.length === 2 && v.rows[1].xuid === C.x, 'pivot with only the low 32 bits finds the player');
// ranked-only views
r = await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 9 20000011=5`);
check(r.text.startsWith('OK 0 1'), 'ranked view from a Player Match refused');
r = await post('/lb/write', A, `${S_RANKED_ALONE}\nW ${A.x} 9 20000011=5`);
check(r.text.startsWith('OK 0 1'), 'ranked view with nobody else refused');
r = await post('/lb/write', A, `${S_RANKED}\nW ${A.x} 9 20000011=5`);
check(r.text.startsWith('OK 1 0'), 'ranked view from a 2-player Ranked match counts');
r = await post('/lb/write', A, `${S_MODDED}\nW ${A.x} 2 20000011=500`);
check(r.text.startsWith('OK 0 1'), 'modded game refused');
r = await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 2 20000011=-5`);
check(r.text.startsWith('OK 0 1'), 'negative value refused');
r = await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 2 20000011=99999999`);
check(r.text.startsWith('OK 0 1'), 'impossible step refused');
// last-value view 0x13
await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 19 20000032=40 10000030=2`);
await post('/lb/write', A, `${S_PLAYER}\nW ${A.x} 19 20000032=35 10000030=4`);
v = parse((await post('/lb/read', A, `list 19 ${A.x}`)).text)[0];
check(v.rows[0].rating === 35 && v.rows[0].cols[3] === 4, 'view 0x13 keeps the last value');
// reports about other players: D never writes for itself
const D = '0009000000000004';
await post('/lb/write', A, `${S_PLAYER}\nW ${D} 2 20000011=4\nW ${B.x} 2 20000011=50`);
await post('/lb/write', C, `${S_PLAYER}\nW ${D} 2 20000011=4`);
await env.DB.prepare('UPDATE lb_reports SET at = at - 400').bind().run();
v = parse((await post('/lb/read', A, `list 2 ${D} ${B.x}`)).text)[0];
const d = v.rows.find((x) => x.xuid === D && x.rank > 0), b = v.rows.find((x) => x.xuid === B.x);
check(d && d.rating === 4, 'report used once for a player whose game does not write: ' + (d && d.rating));
check(b && b.rating === 20, 'report ignored for a player who writes their own stats');
// auth
r = await post('/lb/write', { ...A, k: '9'.repeat(40) }, `${S_PLAYER}\nW ${A.x} 2 20000011=5`);
check(r.status === 403, 'wrong key for an XUID -> 403');
r = await post('/lb/read', { ...A, x: 'nothex' }, 'rank 1 10 2');
check(r.status === 400, 'bad XUID -> 400');
console.log(fails ? `${fails} FAILED` : 'ALL PASSED');
