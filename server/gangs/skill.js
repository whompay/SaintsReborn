// Saints Reborn TrueSkill: a stand-in for the skill rating Xbox Live kept per
// ranked mode (the first six STATISTICS boards: views 0xFFFF0000 + mode, with
// the columns TRUESKILL, MU and SIGMA).
//
// At the end of a Ranked match the game writes, for every player, view
// 0xFFFF0000 with property 0x1000800A (relative score) and 0x1000800B (team).
// The rating itself was Xbox Live's job. It starts at mu 3, sigma 1 (the
// defaults in the game: 0x827D93B0, 0x820875F8) and is shown as 0..50.
//
// A match is rated once, when two different players' games reported the same
// result: one game alone can neither invent wins nor lower somebody's rating.

export const SKILL_VIEW = 0xffff0000;  // as written; boards are SKILL_VIEW + mode
const MU = 3, SIGMA = 1, BETA = SIGMA / 2, TAU = SIGMA / 100, DRAW = 0.1;
const PROP_SCORE = 0x1000800a, PROP_TEAM = 0x1000800b;
// Board numbers: 6 and 0 are everyone for themselves, 7, 1, 4 and 2 team modes
// (the game's modes 13, 15 and 14, 16, 17, 18; sub_82363FB0). 3 is co-op, which
// is never ranked.
const FREE_FOR_ALL = new Set([6, 0]), TEAM_MODES = new Set([7, 1, 4, 2]);
const MODES = 8;
const MAX_PLAYERS = 16;
const SAME_MATCH = 90;  // s: reports of one match arrive within this time

export const SKILL_SCHEMA = [
  `CREATE TABLE IF NOT EXISTS skill_reports (id INTEGER PRIMARY KEY AUTOINCREMENT, at INTEGER, writer TEXT, result TEXT, done INTEGER DEFAULT 0)`,
  `CREATE INDEX IF NOT EXISTS skill_reports_result ON skill_reports (result, at)`,
];

export const isSkillView = (v) => v >= SKILL_VIEW && v < SKILL_VIEW + MODES;

// Mu and sigma as the 0..50 number the game shows (and gives achievements for).
export function skillLevel(mu, sigma) {
  return Math.max(0, Math.min(50, Math.floor(((mu - 3 * sigma) * 50) / (2 * MU) + 1e-9)));
}
// Columns of a skill board row: level, games, mu, sigma ("3" = a decimal number).
export function skillColumns(data) {
  const mu = data.mu ?? MU, sigma = data.sigma ?? SIGMA;
  return `3d=${skillLevel(mu, sigma)}/2 3e=${data.games || 0}/2 3f=${mu.toFixed(4)}/3 40=${sigma.toFixed(4)}/3`;
}

// ------------------------------------------------------------- the maths --
// TrueSkill (Herbrich, Minka, Graepel 2006): message passing over the factor
// graph skills -> performances -> team performances -> differences.
const pdf = (x) => Math.exp((-x * x) / 2) / Math.sqrt(2 * Math.PI);
function erfc(x) {
  const z = Math.abs(x), t = 1 / (1 + z / 2);
  const r = t * Math.exp(-z * z - 1.26551223 + t * (1.00002368 + t * (0.37409196 + t * (0.09678418 + t * (-0.18628806 +
    t * (0.27886807 + t * (-1.13520398 + t * (1.48851587 + t * (-0.82215223 + t * 0.17087277)))))))));
  return x >= 0 ? r : 2 - r;
}
const cdf = (x) => erfc(-x / Math.SQRT2) / 2;
function ppf(p) {  // inverse of cdf, by bisection
  let lo = -10, hi = 10;
  for (let i = 0; i < 80; i++) { const m = (lo + hi) / 2; if (cdf(m) < p) lo = m; else hi = m; }
  return (lo + hi) / 2;
}
const vWin = (t, e) => { const d = cdf(t - e); return d > 1e-12 ? pdf(t - e) / d : -(t - e); };
const wWin = (t, e) => { const v = vWin(t, e); return v * (v + t - e); };
function vDraw(t, e) {
  const a = Math.abs(t), d = cdf(e - a) - cdf(-e - a);
  const v = d > 1e-12 ? (pdf(-e - a) - pdf(e - a)) / d : e - a;
  return t < 0 ? -v : v;
}
function wDraw(t, e) {
  const a = Math.abs(t), d = cdf(e - a) - cdf(-e - a);
  if (d <= 1e-12) return 1;
  const v = vDraw(a, e);
  return v * v + ((e - a) * pdf(e - a) - (-e - a) * pdf(-e - a)) / d;
}
// Gaussians as precision (p) and precision * mean (t).
const mul = (a, b) => ({ p: a.p + b.p, t: a.t + b.t });
const div = (a, b) => ({ p: a.p - b.p, t: a.t - b.t });

// teams: best first, [{ place, players: [{ mu, sigma }] }]; equal places = a
// draw. Returns the new { mu, sigma } in the same shape.
export function rate(teams, { beta = BETA, tau = TAU, draw = DRAW } = {}) {
  const priors = teams.map((t) => t.players.map((x) => ({ mu: x.mu, v: x.sigma * x.sigma + tau * tau })));
  const perf = priors.map((ps) => {
    const mu = ps.reduce((s, x) => s + x.mu, 0), v = ps.reduce((s, x) => s + x.v + beta * beta, 0);
    return { p: 1 / v, t: mu / v };
  });
  const n = teams.length;
  const down = Array.from({ length: n - 1 }, () => ({ p: 0, t: 0 }));  // message from difference i to team i
  const up = Array.from({ length: n - 1 }, () => ({ p: 0, t: 0 }));    // ... to team i + 1
  const team = (i, skip) => {
    let g = perf[i];
    if (i < n - 1 && skip !== i) g = mul(g, down[i]);
    if (i > 0 && skip !== i - 1) g = mul(g, up[i - 1]);
    return g;
  };
  const step = (i) => {
    const a = team(i, i), b = team(i + 1, i);
    const ma = a.t / a.p, mb = b.t / b.p, va = 1 / a.p, vb = 1 / b.p;
    const c2 = va + vb, c = Math.sqrt(c2), d = ma - mb;
    const size = teams[i].players.length + teams[i + 1].players.length;
    const e = ppf((draw + 1) / 2) * Math.sqrt(size) * beta;
    const tie = teams[i].place === teams[i + 1].place;
    const v = tie ? vDraw(d / c, e / c) : vWin(d / c, e / c);
    const w = Math.min(tie ? wDraw(d / c, e / c) : wWin(d / c, e / c), 1 - 1e-9);
    const m = d + c * v, s = c2 * (1 - w);  // the difference once the result is known
    const g = div({ p: 1 / s, t: m / s }, { p: 1 / c2, t: d / c2 });
    if (g.p <= 1e-12) return 0;
    const gm = g.t / g.p, gv = 1 / g.p;
    const na = { p: 1 / (gv + vb), t: (mb + gm) / (gv + vb) };
    const nb = { p: 1 / (gv + va), t: (ma - gm) / (gv + va) };
    const change = Math.abs(na.t - down[i].t) + Math.abs(na.p - down[i].p) + Math.abs(nb.t - up[i].t) + Math.abs(nb.p - up[i].p);
    down[i] = na;
    up[i] = nb;
    return change;
  };
  for (let round = 0; round < 50; round++) {
    let change = 0;
    for (let i = 0; i < n - 1; i++) change = Math.max(change, step(i));
    for (let i = n - 3; i > 0; i--) change = Math.max(change, step(i));
    if (change < 1e-7) break;
  }
  return teams.map((t, i) => {
    const before = perf[i], after = team(i, -1);
    const vt = 1 / before.p, mt = before.t / before.p, va = 1 / after.p, ma = after.t / after.p;
    return priors[i].map((x) => {
      const k = x.v / vt;
      return { mu: x.mu + k * (ma - mt), sigma: Math.sqrt(Math.max(x.v - k * k * (vt - va), 1e-6)) };
    });
  });
}

// ------------------------------------------------------------ the server --
// Rows of one report -> teams, best first, or null when it cannot be rated.
export function placeTeams(mode, rows) {
  const teams = new Map();
  for (const r of rows) {
    const id = FREE_FOR_ALL.has(mode) ? r.xuid : String(r.team);
    if (!teams.has(id)) teams.set(id, []);
    teams.get(id).push(r);
  }
  if (teams.size < 2) return null;
  const list = [...teams.values()];
  // Every member carrying the same number = the team's score, else each their own share of it.
  const shared = list.some((t) => t.length > 1) && list.every((t) => t.every((r) => r.score === t[0].score));
  const scored = list.map((t) => ({ score: shared ? t[0].score : t.reduce((s, r) => s + r.score, 0), xuids: t.map((r) => r.xuid).sort() }));
  scored.sort((a, b) => b.score - a.score || (a.xuids[0] < b.xuids[0] ? -1 : 1));
  let place = 0;
  return scored.map((t, i) => {
    if (i && t.score !== scored[i - 1].score) place = i;
    return { place, xuids: t.xuids };
  });
}

// One game's report of a finished Ranked match. rows: [{ xuid, props }].
// Returns 'rated', 'waiting' (for a second report), 'counted' or 'refused'.
export async function submitSkill(db, me, session, rows, now) {
  const all = async (sql, ...a) => (await db.prepare(sql).bind(...a).all()).results || [];
  const run = async (sql, ...a) => db.prepare(sql).bind(...a).run();
  const mode = session.mode;
  if (session.modded || !session.ranked || !(FREE_FOR_ALL.has(mode) || TEAM_MODES.has(mode))) return 'refused';
  if (rows.length < 2 || rows.length > MAX_PLAYERS) return 'refused';
  // A player's friends-list XUID and gang account are the same player.
  const marks = rows.map(() => '?').join(',');
  const ids = rows.map((r) => r.xuid);
  const known = await all(`SELECT xuid, alt FROM players WHERE xuid IN (${marks}) OR alt IN (${marks})`, ...ids, ...ids);
  const account = new Map();
  for (const p of known) if (p.alt) account.set(p.alt, p.xuid);
  for (const p of known) account.set(p.xuid, p.xuid);
  const clean = [];
  for (const r of rows) {
    const score = Number(r.props[PROP_SCORE] ?? 0), team = Number(r.props[PROP_TEAM] ?? 0);
    if (!Number.isFinite(score) || !Number.isFinite(team)) return 'refused';
    clean.push({ xuid: account.get(r.xuid) || r.xuid, score, team });
  }
  if (new Set(clean.map((r) => r.xuid)).size !== clean.length) return 'refused';
  if (!clean.some((r) => r.xuid === me.xuid)) return 'refused';  // only from somebody who was in it
  const teams = placeTeams(mode, clean);
  if (!teams) return 'refused';

  const result = `${mode}|${session.id}|${teams.map((t) => `${t.place}:${t.xuids.join(',')}`).join('|')}`;
  const since = now - SAME_MATCH;
  if ((await all('SELECT id FROM skill_reports WHERE result = ? AND done = 1 AND at >= ? LIMIT 1', result, since)).length) return 'counted';
  await run('INSERT INTO skill_reports (at, writer, result) VALUES (?, ?, ?)', now, me.xuid, result);
  const writers = await all('SELECT DISTINCT writer FROM skill_reports WHERE result = ? AND done = 0 AND at >= ?', result, since);
  if (writers.length < 2) return 'waiting';
  // Two reports can get here at the same time: only the one that marks them rates the match.
  const mine = await all('UPDATE skill_reports SET done = 1 WHERE result = ? AND done = 0 AND at >= ? RETURNING id', result, since);
  if (mine.length < 2) return 'counted';

  const view = SKILL_VIEW + mode;
  const players = teams.flatMap((t) => t.xuids);
  const old = new Map();
  for (const r of await all(`SELECT xuid, data FROM lb WHERE view = ? AND xuid IN (${marks})`, view, ...players))
    old.set(r.xuid, JSON.parse(r.data || '{}'));
  const get = (x) => ({ mu: MU, sigma: SIGMA, games: 0, ...(old.get(x) || {}) });
  const rated = rate(teams.map((t) => ({ place: t.place, players: t.xuids.map(get) })));
  const values = [];
  teams.forEach((t, i) => t.xuids.forEach((x, k) => {
    const { mu, sigma } = rated[i][k];
    values.push(x, view, Math.round((mu - 3 * sigma) * 1000), JSON.stringify({ mu, sigma, games: get(x).games + 1 }), now);
  }));
  await run(`INSERT OR REPLACE INTO lb (xuid, view, rating, data, updated) VALUES ${players.map(() => '(?, ?, ?, ?, ?)').join(', ')}`, ...values);
  await run('DELETE FROM skill_reports WHERE at < ?', now - 86400);
  return 'rated';
}
