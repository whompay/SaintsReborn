// Saints Reborn leaderboards: a stand-in for Xbox Live stats (XSessionWriteStats /
// XUserCreateStatsEnumerator / XUserReadStats). The runtime (rexglue-sdk
// xam_stats_live.inc) POSTs plain text to /lb/write and /lb/read.
//
// Views, columns and how each column adds up come from the game's own title data
// (SPA "XVC2" section in default.xex):
// [column attribute id, property id, aggregation] with aggregation 1 = last value,
// 3 = sum, 11 = max. Attribute 0xFFFE is the rating the board is sorted by.
// View flag 0x10 = ranked (arbitrated) view: only counted from Ranked matches
// with at least 2 players. The TrueSkill boards (skill.js) are kept in the same
// table, as views 0xFFFF0000 + mode.
import { SKILL_VIEW, SKILL_SCHEMA, isSkillView, skillColumns, submitSkill } from './skill.js';

export const LB_VIEWS = {
  0x1: { flags: 0x0, cols: [[0xfffe, 0x20000009, 1], [0x0002, 0x1000000a, 1], [0x0004, 0x1000000c, 3], [0x0003, 0x1000000b, 1], [0x0005, 0x1000000d, 1], [0x0007, 0x1000000f, 1]] },  // Kills leaderboard
  0x2: { flags: 0x0, cols: [[0xfffe, 0x20000011, 3], [0x0001, 0x10000012, 3], [0x0002, 0x10000013, 3], [0x0003, 0x10000014, 11], [0x0005, 0x10000016, 3], [0x0006, 0x10000017, 3], [0x0007, 0x10000018, 3], [0x0008, 0x10000019, 3], [0x0009, 0x1000001a, 3], [0x000a, 0x1000001b, 3], [0x000b, 0x1000001c, 3]] },  // MP kills / weapons
  0x3: { flags: 0x0, cols: [[0xfffe, 0x2000001e, 3], [0x0001, 0x1000001d, 3], [0x0002, 0x1000001f, 3], [0x0003, 0x20000011, 3], [0x0004, 0x10000024, 3]] },  // chains
  0x4: { flags: 0x0, cols: [[0xfffe, 0x20000023, 3], [0x0001, 0x10000020, 3], [0x0002, 0x10000022, 3], [0x0003, 0x10000021, 3], [0x0004, 0x20000011, 3]] },  // tagging / Blinged Out Ride
  0x5: { flags: 0x0, cols: [[0xfffe, 0x2000001e, 3], [0x0001, 0x1000001d, 3], [0x0002, 0x1000001f, 3], [0x0003, 0x20000011, 3], [0x0004, 0x10000024, 3]] },
  0x6: { flags: 0x10, cols: [[0xfffe, 0x2000001e, 3], [0x0001, 0x1000001d, 3], [0x0002, 0x1000001f, 3], [0x0003, 0x20000011, 3], [0x0004, 0x10000024, 3]] },
  0x7: { flags: 0x10, cols: [[0xfffe, 0x2000001e, 3], [0x0001, 0x1000001d, 3], [0x0002, 0x1000001f, 3], [0x0003, 0x20000011, 3], [0x0004, 0x10000024, 3]] },
  0x8: { flags: 0x10, cols: [[0xfffe, 0x20000023, 3], [0x0001, 0x10000020, 3], [0x0002, 0x10000022, 3], [0x0003, 0x10000021, 3], [0x0004, 0x20000011, 3]] },
  0x9: { flags: 0x10, cols: [[0xfffe, 0x20000011, 3], [0x0001, 0x10000012, 3], [0x0002, 0x10000013, 3], [0x0003, 0x10000014, 11], [0x0005, 0x10000016, 3], [0x0006, 0x10000017, 3], [0x0007, 0x10000018, 3], [0x0008, 0x10000019, 3], [0x0009, 0x1000001a, 3], [0x000a, 0x1000001b, 3], [0x000b, 0x1000001c, 3]] },
  0xa: { flags: 0x0, cols: [[0xfffe, 0x20000015, 3], [0x0001, 0x10000025, 3], [0x0002, 0x10000026, 3], [0x0003, 0x10000027, 3], [0x0004, 0x10000028, 3], [0x0005, 0x10000029, 3], [0x0006, 0x1000002a, 3], [0x0007, 0x1000002b, 3]] },  // deaths
  0xb: { flags: 0x10, cols: [[0xfffe, 0x20000015, 3], [0x0001, 0x10000025, 3], [0x0002, 0x10000026, 3], [0x0003, 0x10000027, 3], [0x0004, 0x10000028, 3], [0x0005, 0x10000029, 3], [0x0006, 0x1000002a, 3], [0x0007, 0x1000002b, 3]] },
  0xc: { flags: 0x0, cols: [[0x0001, 0x20000015, 3], [0xfffe, 0x20000011, 3]] },  // kills / deaths
  0xd: { flags: 0x10, cols: [[0x0001, 0x20000015, 3], [0xfffe, 0x20000011, 3]] },
  0xe: { flags: 0x10, cols: [[0x0001, 0x20000015, 3], [0xfffe, 0x20000011, 3]] },
  0xf: { flags: 0x0, cols: [[0x0001, 0x20000015, 3], [0xfffe, 0x20000011, 3]] },
  0x10: { flags: 0x0, cols: [[0xfffe, 0x20000011, 3], [0x0001, 0x1000002c, 3]] },  // pimp kills
  0x11: { flags: 0x10, cols: [[0xfffe, 0x20000011, 3], [0x0001, 0x1000002c, 3]] },
  0x12: { flags: 0x0, cols: [[0xfffe, 0x2000002d, 3]] },  // Multiplayer Money
  0x13: { flags: 0x20, cols: [[0x0003, 0x10000030, 1], [0x0004, 0x10000031, 1], [0x0005, 0x2000001e, 1], [0x0006, 0x1000002c, 1], [0xfffe, 0x20000032, 1], [0x0001, 0x1000002e, 1], [0x0007, 0x10000033, 1], [0x0002, 0x1000003d, 1], [0x0008, 0x1000002f, 1], [0x0009, 0x10000034, 1]] },  // player career (Big Ass Chains)
  0x14: { flags: 0x0, cols: [[0xfffe, 0x20000037, 3], [0x0002, 0x20000038, 3], [0x0001, 0x1000003b, 3], [0x0004, 0x1000003c, 3]] },
  0x15: { flags: 0x0, cols: [[0xfffe, 0x2000001e, 1]] },  // Scourge of the Air
};
const RATING = 0xfffe;
const RANKED_VIEW = 0x10;
const MAX_ROWS = 100;
const MAX_STEP = 1000000;      // biggest amount one match may add to a summed column
const MAX_VALUE = 2000000000;  // biggest value any column may hold
const REPORT_DELAY = 300;      // s before a report about another player is used
const SELF_FRESH = 30 * 86400; // a player whose own game wrote stats in this window is never written by others

export const LB_SCHEMA = [
  `CREATE TABLE IF NOT EXISTS lb (xuid TEXT NOT NULL, view INTEGER NOT NULL, rating INTEGER NOT NULL DEFAULT 0, data TEXT, updated INTEGER, PRIMARY KEY (xuid, view))`,
  `CREATE INDEX IF NOT EXISTS lb_rank ON lb (view, rating DESC, updated ASC)`,
  `CREATE TABLE IF NOT EXISTS lb_self (xuid TEXT PRIMARY KEY, at INTEGER)`,
  `CREATE TABLE IF NOT EXISTS lb_reports (id INTEGER PRIMARY KEY AUTOINCREMENT, at INTEGER, writer TEXT, target TEXT, view INTEGER, data TEXT, done INTEGER DEFAULT 0)`,
  `CREATE INDEX IF NOT EXISTS lb_reports_due ON lb_reports (done, at)`,
  ...SKILL_SCHEMA,
];

const now = () => Math.floor(Date.now() / 1000);
async function q(db, sql, ...a) { return (await db.prepare(sql).bind(...a).all()).results || []; }
async function one(db, sql, ...a) { return await db.prepare(sql).bind(...a).first(); }
async function run(db, sql, ...a) { return await db.prepare(sql).bind(...a).run(); }
async function note(db, xuid, what) {
  await run(db, 'INSERT INTO log (at, xuid, what) VALUES (?, ?, ?)', now(), xuid, String(what).slice(0, 2000));
}
const isBoard = (v) => !!LB_VIEWS[v] || isSkillView(v);
const isXuid = (s) => /^[0-9a-f]{16}$/.test(s);
const cleanName = (s) => String(s || '').replace(/[^\x20-\x7e]/g, '').trim().slice(0, 15);

// Column values one write gives a view: { attr: number } (only this view's properties).
function viewValues(view, props) {
  const v = LB_VIEWS[view];
  if (!v) return null;
  const out = {};
  for (const [attr, prop] of v.cols) {
    if (props[prop] === undefined) continue;
    out[attr] = props[prop];
  }
  return Object.keys(out).length ? out : null;
}

// Adds one write to a stored row. Returns null when the write is not believable.
export function aggregate(view, old, add) {
  const v = LB_VIEWS[view];
  const data = { ...(old || {}) };
  for (const [attr, , agg] of v.cols) {
    if (add[attr] === undefined) continue;
    const x = Number(add[attr]);
    if (!Number.isFinite(x) || x < 0 || x > MAX_VALUE) return null;
    const cur = Number(data[attr] || 0);
    if (agg === 3) {
      if (x > MAX_STEP) return null;
      data[attr] = Math.min(cur + x, MAX_VALUE);
    } else if (agg === 11) {
      data[attr] = Math.max(cur, x);
    } else {
      data[attr] = x;
    }
  }
  return data;
}

async function applyRow(db, xuid, view, add) {
  const row = await one(db, 'SELECT data FROM lb WHERE xuid = ? AND view = ?', xuid, view);
  const data = aggregate(view, row ? JSON.parse(row.data || '{}') : null, add);
  if (!data) return false;
  const rating = Math.trunc(Number(data[RATING] || 0));
  await run(db, 'INSERT OR REPLACE INTO lb (xuid, view, rating, data, updated) VALUES (?, ?, ?, ?, ?)',
            xuid, view, rating, JSON.stringify(data), now());
  return true;
}

// Reports one game sent about another player (the game writes a row for every
// player in the match). Used only for players whose own game does not write
// (older builds), once per identical report, after REPORT_DELAY.
async function applyDueReports(db) {
  const due = await q(db, 'SELECT * FROM lb_reports WHERE done = 0 AND at < ? ORDER BY id LIMIT 50', now() - REPORT_DELAY);
  for (const r of due) {
    const cur = await one(db, 'SELECT done FROM lb_reports WHERE id = ?', r.id);
    if (!cur || cur.done) continue;  // counted with an identical one above
    // identical reports from other players in the same match count once
    await run(db, 'UPDATE lb_reports SET done = 1 WHERE done = 0 AND target = ? AND view = ? AND data = ? AND at BETWEEN ? AND ?',
              r.target, r.view, r.data, r.at - 600, r.at + 600);
    const self = await one(db, 'SELECT at FROM lb_self WHERE xuid = ?', r.target);
    if (self && self.at > r.at - SELF_FRESH) continue;  // their own game reports for them
    const ok = await applyRow(db, r.target, r.view, JSON.parse(r.data));
    await note(db, r.writer, `lb report used: ${r.target} view ${r.view} ${r.data}${ok ? '' : ' (refused)'}`);
  }
}

// The player making the request: the gang account (X-SR-Xuid + X-SR-Key, first
// use ties the XUID to the key, like the gangs login).
export async function lbPlayer(db, xuid, key, name, puid, bindAlt) {
  if (!isXuid(xuid) || !/^[0-9a-f]{32,64}$/.test(key)) return { status: 400 };
  const p = await one(db, 'SELECT key, name, alt FROM players WHERE xuid = ?', xuid);
  if (p && p.key !== key) return { status: 403 };
  const n = cleanName(name) || (p && p.name) || 'Player';
  if (!p) await run(db, 'INSERT INTO players (xuid, key, name, created, last_seen) VALUES (?, ?, ?, ?, ?)', xuid, key, n, now(), now());
  else await run(db, 'UPDATE players SET name = ?, last_seen = ? WHERE xuid = ?', n, now(), xuid);
  const me = { xuid, name: n, alt: (p && p.alt) || '' };
  if (bindAlt && puid) await bindAlt(db, me, puid);
  return { status: 200, me };
}

// Body lines:
//   S <session flags hex> <other players> <ranked 0/1> <modded 0/1> [<mode> <session id>]
//   W <target xuid> <view> <prop hex>=<value> ...
export async function lbWrite(db, me, text) {
  await applyDueReports(db);
  let session = { flags: 0, others: 0, ranked: false, modded: false, mode: -1, id: '' };
  const skill = new Map();
  let used = 0, refused = 0;
  for (const line of text.split('\n')) {
    const t = line.trim().split(/\s+/);
    if (t[0] === 'S') {
      session = { flags: parseInt(t[1], 16) || 0, others: parseInt(t[2], 10) || 0, ranked: t[3] === '1', modded: t[4] === '1',
                  mode: /^[0-9]$/.test(t[5] || '') ? Number(t[5]) : -1, id: isXuid(t[6] || '') ? t[6] : '' };
      continue;
    }
    if (t[0] !== 'W' || t.length < 4) continue;
    const target = (t[1] || '').toLowerCase();
    const view = parseInt(t[2], 10);
    const props = {};
    for (const kv of t.slice(3)) {
      const [k, v] = kv.split('=');
      const prop = parseInt(k, 16) >>> 0;
      const val = Number(v);
      if (Number.isFinite(val)) props[prop] = val;
    }
    if (isXuid(target) && view === SKILL_VIEW) { skill.set(target, { xuid: target, props }); continue; }
    if (!isXuid(target) || !LB_VIEWS[view]) { refused++; continue; }
    if (session.modded) { refused++; continue; }
    if ((LB_VIEWS[view].flags & RANKED_VIEW) && !(session.ranked && session.others >= 1)) { refused++; continue; }
    const add = viewValues(view, props);
    if (!add) continue;
    if (target === me.xuid || target === me.alt) {
      if (await applyRow(db, me.xuid, view, add)) used++; else refused++;
      await run(db, 'INSERT OR REPLACE INTO lb_self (xuid, at) VALUES (?, ?)', me.xuid, now());
    } else {
      await run(db, 'INSERT INTO lb_reports (at, writer, target, view, data) VALUES (?, ?, ?, ?, ?)',
                now(), me.xuid, target, view, JSON.stringify(add));
    }
  }
  const rated = skill.size ? await submitSkill(db, me, session, [...skill.values()], now()) : '';
  await note(db, me.xuid, `lb write: ${used} used, ${refused} refused${rated && `, skill ${rated}`} | ${text.replace(/\n/g, ' | ').slice(0, 1500)}`);
  return `OK ${used} ${refused}\n`;
}

function rowLine(view, r, rank) {
  const data = JSON.parse(r.data || '{}');
  // value/type: XUSER_DATA type from the property id (1 = 32-bit, 2 = 64-bit, 3 = decimal)
  const cols = isSkillView(view) ? [skillColumns(data)] : LB_VIEWS[view].cols.map(([attr, prop]) => `${attr.toString(16)}=${Math.trunc(Number(data[attr] || 0))}/${prop >>> 28 === 1 ? 1 : 2}`);
  return `r ${r.xuid} ${rank} ${r.rating} ${cols.join(' ')} ${cleanName(r.name) || 'Player'}`;
}
async function rankOf(db, view, r) {
  const c = await one(db, 'SELECT COUNT(*) AS n FROM lb WHERE view = ? AND (rating > ? OR (rating = ? AND updated < ?))',
                      view, r.rating, r.rating, r.updated);
  return 1 + (c ? Number(c.n) : 0);
}
const ROW_SQL = 'SELECT lb.xuid, lb.rating, lb.data, lb.updated, p.name FROM lb LEFT JOIN players p ON p.xuid = lb.xuid';

// Body lines (one per request, answers in the same order):
//   rank <first rank> <rows> <view> [<view> ...]
//   xuid <pivot xuid> <rows> <view> [<view> ...]
//   list <view>[,<view>...] <xuid> [<xuid> ...]
// Answer per view: "V <view> <total rows> <rows>" then that many
//   "r <xuid> <rank> <rating> <attr hex>=<value>/<type> ... <name>" lines.
export async function lbRead(db, me, text) {
  await applyDueReports(db);
  const out = [];
  for (const line of text.split('\n')) {
    const t = line.trim().split(/\s+/);
    if (!t[0]) continue;
    if (t[0] === 'list') {
      const views = (t[1] || '').split(',').map((v) => parseInt(v, 10)).filter(isBoard);
      const xuids = t.slice(2, 2 + MAX_ROWS).map((x) => x.toLowerCase()).filter(isXuid)
        .map((x) => (x === me.alt ? me.xuid : x));
      for (const view of views) {
        const total = await one(db, 'SELECT COUNT(*) AS n FROM lb WHERE view = ?', view);
        const rows = [];
        for (const x of xuids) {
          const r = await one(db, `${ROW_SQL} WHERE lb.view = ? AND (lb.xuid = ? OR p.alt = ?)`, view, x, x);
          if (r) { rows.push(rowLine(view, r, await rankOf(db, view, r))); continue; }
          // No stats yet: a row of zeros (unranked), so the STATISTICS screen shows 0 instead of blanks.
          const p = await one(db, 'SELECT xuid, name FROM players WHERE xuid = ? OR alt = ? LIMIT 1', x, x);
          rows.push(rowLine(view, { xuid: p ? p.xuid : x, rating: 0, data: '{}', name: p ? p.name : (x === me.xuid ? me.name : '') }, 0));
        }
        out.push(`V ${view} ${total ? total.n : 0} ${rows.length}`, ...rows);
      }
      continue;
    }
    const rows = Math.max(1, Math.min(MAX_ROWS, parseInt(t[2], 10) || 10));
    const views = t.slice(3).map((v) => parseInt(v, 10)).filter(isBoard);
    for (const view of views) {
      const total = await one(db, 'SELECT COUNT(*) AS n FROM lb WHERE view = ?', view);
      let start = 1;
      if (t[0] === 'rank') {
        start = Math.max(1, parseInt(t[1], 10) || 1);
      } else {
        let pivot = (t[1] || '').toLowerCase();
        if (pivot === me.alt) pivot = me.xuid;
        // A pivot with only its low 32 bits (older runtime): this player when they match, else by suffix.
        if (pivot.startsWith('00000000') && me.xuid.endsWith(pivot.slice(8))) pivot = me.xuid;
        let r = isXuid(pivot) ? await one(db, `${ROW_SQL} WHERE lb.view = ? AND (lb.xuid = ? OR p.alt = ?)`, view, pivot, pivot) : null;
        if (!r && isXuid(pivot) && pivot.startsWith('00000000'))
          r = await one(db, `${ROW_SQL} WHERE lb.view = ? AND substr(lb.xuid, 9) = ? LIMIT 1`, view, pivot.slice(8));
        if (!r) { out.push(`V ${view} ${total ? total.n : 0} 0`); continue; }
        start = Math.max(1, (await rankOf(db, view, r)) - Math.floor(rows / 2));
      }
      const list = await q(db, `${ROW_SQL} WHERE lb.view = ? ORDER BY lb.rating DESC, lb.updated ASC LIMIT ? OFFSET ?`,
                           view, rows, start - 1);
      out.push(`V ${view} ${total ? total.n : 0} ${list.length}`, ...list.map((r, i) => rowLine(view, r, start + i)));
    }
  }
  return out.join('\n') + '\n';
}
