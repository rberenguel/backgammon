// Over-time Equity Analysis & Standalone Super Coach (persisted in localStorage)
// Tracks decision-weighted PR, rolling per-category error curves (with 3-segment
// shape detection), recurring sub-patterns, concrete drills, and recent mistake examples.

const STORAGE_KEY = 'bg_tutor_history_v1';

const CATEGORY_META = {
  opening: {
    label: 'opening play',
    headline: 'opening replies & first-two-roll development',
    drill: 'prioritize making the 5-pt (3-1), bar-pt (6-1), 4-pt (4-2), or splitting back checkers (24/23, 24/22) while bringing builders down from the midpoint.',
  },
  missed_hit: {
    label: 'passing up hits',
    headline: 'hesitating to attack loose blots',
    drill: 'when your opponent leaves a blot in your home or outer board, ask first: "what happens if I hit?" gaining tempo + sending a checker back usually outweighs a small return-shot risk.',
  },
  reckless_hit: {
    label: 'over-aggressive hitting',
    headline: 'hitting when quiet structure is stronger',
    drill: 'avoid loose hits when you already lead the race, have a weaker home board, or would break a key anchor/prime just to pick up a stray blot.',
  },
  blot_exposure: {
    label: 'leaving extra blots',
    headline: 'unnecessary shot exposure in contact',
    drill: 'count direct return shots (1–6 pips) before leaving a blot. play safe when ahead in the race or facing a strong opponent home board.',
  },
  key_points: {
    label: 'missing key points',
    headline: 'overlooking high-value anchors & blocking points',
    drill: 'scan for the golden 5-point, bar-point (7), and 4-point on every roll before considering safe-but-passive moves.',
  },
  back_checkers: {
    label: 'back-checker timing',
    headline: 'escaping vs. holding an anchor in opponent’s home',
    drill: 'escape back checkers early when the opponent is building a prime; hold a high anchor (20/21-pt) when behind in the race to keep contact alive.',
  },
  bearoff: {
    label: 'bear-off & race',
    headline: 'pip wastage & non-contact efficiency',
    drill: 'in pure races, keep an even distribution across points 6–4, avoid piling checkers onto the 1/2-points, and clear from the back unless bearing off safely.',
  },
  cube: {
    label: 'doubling cube',
    headline: 'double, take & drop thresholds',
    drill: 'double around 70–75% win chances (earlier in volatile contact, slightly later in pure races); take up to ~75% unless gammon losses are heavy.',
  },
  general: {
    label: 'positional play',
    headline: 'builder flexibility & midgame coordination',
    drill: 'unstack heavy points (6-pt / 13-pt), diversify your numbers so more rolls work next turn, and keep checkers connected within 6 pips.',
  },
};

const SUBPATTERN_DRILLS = {
  pass_hit: 'check every legal hit first — sending an opponent checker back costs them ~15–25 pips plus tempo.',
  unnecessary_hit: 'skip loose hits when leading the race or when your opponent has a stronger home board.',
  miss_5pt: 'making your own 5-point is the single most valuable point on the board — prioritize it over minor safety.',
  miss_barpt: 'making the 7-point (bar-point) extends your prime and blocks opponent’s 6s from escaping.',
  miss_homept: 'building home-board points turns every future hit into a winning attack.',
  miss_prime: 'extending a 3/4/5-prime traps enemy back checkers far more effectively than passive running.',
  extra_blots: 'count direct shots (especially when behind in board strength) before leaving extra loose blots.',
  miss_bearoff: 'in clean bear-offs, taking checkers off almost always beats shuffling inside unless a gap creates wastage.',
  race_wastage: 'avoid stacking checkers on the 1-pt and 2-pt; keep high points smooth so big rolls don’t waste pips.',
  escape_back: 'run a back checker before the opponent closes a 4+ prime in front of it.',
  hold_anchor: 'don’t abandon a strong anchor prematurely when trailing in the race.',
  opening_dev: 'memorize the standard 15 opening rolls — small opening leaks compound over every game.',
  flexibility: 'keep builders active and diversified instead of burying checkers on deep points.',
  cube_error: 're-check the 25% take point: if you win more than 1 in 4 games (adjusted for gammons), take.',
};

function defaultStore() {
  return {
    games: [], // [{ ts, pr, decisions, blunders, result, matchTarget }]
    cats: {},  // { [cat]: { count, totalLoss, blunders, history: [loss], sub: { [k]: { count, totalLoss, label } }, examples: [] } }
  };
}

function normalizeCat(raw) {
  return {
    count: raw?.count || 0,
    totalLoss: raw?.totalLoss || 0,
    blunders: raw?.blunders || 0,
    history: Array.isArray(raw?.history) ? raw.history : [],
    sub: raw?.sub && typeof raw.sub === 'object' ? raw.sub : {},
    examples: Array.isArray(raw?.examples) ? raw.examples : [],
  };
}

export function loadTutorStore() {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) return defaultStore();
    const parsed = JSON.parse(raw);
    const cats = {};
    if (parsed.cats && typeof parsed.cats === 'object') {
      for (const [k, v] of Object.entries(parsed.cats)) {
        cats[k] = normalizeCat(v);
      }
    }
    return {
      games: Array.isArray(parsed.games) ? parsed.games : [],
      cats,
    };
  } catch {
    return defaultStore();
  }
}

export function saveTutorStore(store) {
  try {
    if (store.games.length > 80) store.games = store.games.slice(-80);
    for (const c of Object.values(store.cats)) {
      if (c.history && c.history.length > 48) c.history = c.history.slice(-48);
      if (c.examples && c.examples.length > 3) c.examples = c.examples.slice(-3);
    }
    localStorage.setItem(STORAGE_KEY, JSON.stringify(store));
  } catch {
    // ignore quota errors
  }
}

export function resetTutorStore() {
  const fresh = defaultStore();
  saveTutorStore(fresh);
  return fresh;
}

function countBlots(points) {
  let blots = 0;
  for (let i = 1; i <= 24; i++) if (points[i] === 1) blots++;
  return blots;
}

function countKeyPoints(points) {
  let k = 0;
  for (let i = 1; i <= 7; i++) if (points[i] >= 2) k++;
  if (points[5] >= 2) k++; // extra weight on golden 5-point
  return k;
}

function countBackCheckers(points) {
  let c = 0;
  for (let i = 19; i <= 24; i++) if (points[i] > 0) c += points[i];
  return c;
}

function applyStepsSimple(board, steps) {
  const pts = [...board.points];
  let wBar = board.whiteBar;
  let wOff = board.whiteOff;
  for (const s of steps || []) {
    if (s.from === 25) wBar--;
    else pts[s.from]--;
    if (s.to === 0) wOff++;
    else if (pts[s.to] === -1) pts[s.to] = 1;
    else pts[s.to]++;
  }
  return { pts, wBar, wOff };
}

function maxPrime(points) {
  let cur = 0, best = 0;
  for (let i = 2; i <= 12; i++) {
    if (points[i] >= 2) { cur++; if (cur > best) best = cur; }
    else cur = 0;
  }
  return best;
}

// Diagnose structured reason(s) for WHY the NN preferred bestSteps over playedSteps
export function diagnoseMoveDifference({ board, plyCount, playedSteps, bestSteps }) {
  if (!bestSteps || bestSteps.length === 0) return { text: '', tags: [] };
  const reasons = [];
  const tags = []; // [{ key, label }]

  const playedHits = (playedSteps || []).filter((s) => s.hit);
  const bestHits = (bestSteps || []).filter((s) => s.hit);
  if (bestHits.length > playedHits.length) {
    const pts = bestHits.map((s) => s.to).join(', ');
    reasons.push(`passes up a hit on pt ${pts}`);
    tags.push({ key: 'pass_hit', label: 'passing up a hit' });
  } else if (playedHits.length > bestHits.length) {
    reasons.push('unnecessary hit when quiet play is stronger');
    tags.push({ key: 'unnecessary_hit', label: 'hitting unnecessarily' });
  }

  const afterPlayed = applyStepsSimple(board, playedSteps);
  const afterBest = applyStepsSimple(board, bestSteps);

  if (afterBest.pts[5] >= 2 && afterPlayed.pts[5] < 2) {
    reasons.push('misses making the golden 5-pt');
    tags.push({ key: 'miss_5pt', label: 'missing the golden 5-point' });
  } else if (afterBest.pts[7] >= 2 && afterPlayed.pts[7] < 2) {
    reasons.push('misses making the bar-pt (7)');
    tags.push({ key: 'miss_barpt', label: 'missing the bar-point (7)' });
  } else {
    const madeHomeBest = [];
    for (let pt = 1; pt <= 6; pt++) {
      if (afterBest.pts[pt] >= 2 && board.points[pt] < 2 && afterPlayed.pts[pt] < 2) {
        madeHomeBest.push(pt);
      }
    }
    if (madeHomeBest.length > 0) {
      reasons.push(`misses making home pt ${madeHomeBest.join('/')}`);
      tags.push({ key: 'miss_homept', label: 'missing home-board points' });
    }
  }

  const prBest = maxPrime(afterBest.pts);
  const prPlayed = maxPrime(afterPlayed.pts);
  if (prBest >= 3 && prBest > prPlayed) {
    reasons.push(`misses building a ${prBest}-prime`);
    tags.push({ key: 'miss_prime', label: 'missing prime extensions' });
  }

  const blotsPlayed = countBlots(afterPlayed.pts);
  const blotsBest = countBlots(afterBest.pts);
  if (blotsPlayed > blotsBest) {
    const diff = blotsPlayed - blotsBest;
    reasons.push(`leaves ${diff} extra blot${diff > 1 ? 's' : ''} (${blotsPlayed} vs ${blotsBest})`);
    tags.push({ key: 'extra_blots', label: 'leaving extra blots' });
  }

  if (board.isPureRace || (board.whiteBar === 0 && board.points.slice(7, 25).every((v) => v <= 0))) {
    if (afterBest.wOff > afterPlayed.wOff) {
      reasons.push('misses bearing off a checker');
      tags.push({ key: 'miss_bearoff', label: 'delaying bear-off' });
    } else if (reasons.length === 0) {
      reasons.push('less efficient distribution / pip wastage in race');
      tags.push({ key: 'race_wastage', label: 'pip wastage in race' });
    }
  }

  if (reasons.length === 0 && countBackCheckers(board.points) > 0) {
    const bcBest = countBackCheckers(afterBest.pts);
    const bcPlayed = countBackCheckers(afterPlayed.pts);
    if (bcBest < bcPlayed) {
      reasons.push('better to escape a back checker');
      tags.push({ key: 'escape_back', label: 'late back-checker escape' });
    } else if (bcBest > bcPlayed) {
      reasons.push('better to hold your anchor');
      tags.push({ key: 'hold_anchor', label: 'breaking anchor too early' });
    }
  }

  if (reasons.length === 0 && plyCount <= 3) {
    reasons.push('suboptimal opening development');
    tags.push({ key: 'opening_dev', label: 'opening book deviation' });
  }
  if (reasons.length === 0) {
    reasons.push('better builder flexibility & connectivity');
    tags.push({ key: 'flexibility', label: 'builder flexibility & connectivity' });
  }

  return { text: reasons.slice(0, 2).join(' · '), tags };
}

export function explainMoveDifference(args) {
  return diagnoseMoveDifference(args).text;
}

export function classifyMovePattern({ board, plyCount, playedSteps, bestSteps }) {
  if (plyCount <= 3) return 'opening';
  if (board.isPureRace || (board.whiteBar === 0 && board.points.slice(7, 25).every((v) => v <= 0))) {
    return 'bearoff';
  }

  const playedHit = (playedSteps || []).some((s) => s.hit);
  const bestHit = (bestSteps || []).some((s) => s.hit);
  if (bestHit && !playedHit) return 'missed_hit';
  if (playedHit && !bestHit) return 'reckless_hit';

  const afterPlayed = applyStepsSimple(board, playedSteps);
  const afterBest = applyStepsSimple(board, bestSteps);

  const blotsPlayed = countBlots(afterPlayed.pts);
  const blotsBest = countBlots(afterBest.pts);
  if (blotsPlayed > blotsBest) return 'blot_exposure';

  const keyPlayed = countKeyPoints(afterPlayed.pts);
  const keyBest = countKeyPoints(afterBest.pts);
  if (keyBest > keyPlayed) return 'key_points';

  if (countBackCheckers(board.points) > 0 &&
      countBackCheckers(afterPlayed.pts) !== countBackCheckers(afterBest.pts)) {
    return 'back_checkers';
  }

  return 'general';
}

export function recordDecision(store, category, equityLoss, meta = null) {
  if (!store.cats[category]) {
    store.cats[category] = normalizeCat({});
  }
  const c = store.cats[category];
  c.count++;
  c.totalLoss += equityLoss;
  if (equityLoss >= 0.08) c.blunders++;
  c.history.push(Number(equityLoss.toFixed(4)));

  if (equityLoss >= 0.035 && meta) {
    if (Array.isArray(meta.tags)) {
      for (const t of meta.tags) {
        if (!c.sub[t.key]) c.sub[t.key] = { count: 0, totalLoss: 0, label: t.label };
        c.sub[t.key].count++;
        c.sub[t.key].totalLoss += equityLoss;
      }
    }
    if (meta.example) {
      c.examples.push(meta.example);
    }
  }
  saveTutorStore(store);
}

export function recordCompletedGame(store, { pr, decisions, blunders, result, matchTarget }) {
  if (decisions <= 0 || pr === null) return;
  store.games.push({
    ts: Date.now(),
    pr: Number(pr.toFixed(1)),
    decisions,
    blunders,
    result,
    matchTarget,
  });
  saveTutorStore(store);
}

// ============================================================================
// Curve-Shape Analyzer (3-segment trajectory + volatility detection)
// Values are PR numbers where LOWER is BETTER.
// ============================================================================

export function analyzeCurveShape(prSeries) {
  const n = prSeries ? prSeries.length : 0;
  if (n < 6) {
    return {
      code: 'warming',
      badge: 'collecting data',
      phrase: 'still collecting enough decisions to read the trend',
      tone: 'neutral',
    };
  }

  const mean = (arr) => arr.reduce((s, x) => s + x, 0) / arr.length;
  const t1 = Math.max(2, Math.floor(n / 3));
  const t2 = Math.max(t1 + 2, Math.floor((2 * n) / 3));
  const early = mean(prSeries.slice(0, t1));
  const mid = mean(prSeries.slice(t1, t2));
  const recent = mean(prSeries.slice(t2));
  const overall = mean(prSeries);

  const variance = prSeries.reduce((s, x) => s + (x - overall) ** 2, 0) / n;
  const std = Math.sqrt(variance);

  const d1 = mid - early;     // negative = improved from early -> mid
  const d2 = recent - mid;    // negative = improved from mid -> recent
  const totalDelta = recent - early; // negative = improved overall

  // Thresholds in PR points (1 PR = 0.002 equity loss)
  const small = 1.5;
  const strong = 3.5;

  // 1. V-shape / inverted-V shapes first (most insightful!)
  if (d1 <= -2.0 && d2 >= 2.0) {
    return {
      code: 'improved_regressing',
      badge: 'improved, now regressing',
      phrase: `you improved earlier (${early.toFixed(1)} → ${mid.toFixed(1)} pr) but have slipped back to ${recent.toFixed(1)} pr lately`,
      tone: 'warn',
    };
  }
  if (d1 >= 2.0 && d2 <= -2.0) {
    return {
      code: 'recovering',
      badge: 'recovering',
      phrase: `after a rough patch (${mid.toFixed(1)} pr), you’re bouncing back cleanly (${recent.toFixed(1)} pr)`,
      tone: 'good',
    };
  }

  // 2. Monotonic / net improvements
  if (totalDelta <= -strong && d2 <= 0.8) {
    return {
      code: 'breakthrough',
      badge: 'strong improvement',
      phrase: `strong upward trajectory — dropped from ${early.toFixed(1)} to ${recent.toFixed(1)} pr`,
      tone: 'good',
    };
  }
  if (totalDelta <= -small && d2 <= 1.0) {
    return {
      code: 'improving',
      badge: 'improving slightly',
      phrase: `improving gradually (${early.toFixed(1)} → ${recent.toFixed(1)} pr)`,
      tone: 'good',
    };
  }

  // 3. Monotonic / net regressions
  if (totalDelta >= strong && d2 >= -0.8) {
    return {
      code: 'regressing',
      badge: 'slipping lately',
      phrase: `errors have crept up from ${early.toFixed(1)} to ${recent.toFixed(1)} pr recently`,
      tone: 'warn',
    };
  }
  if (totalDelta >= small && d2 >= -1.0) {
    return {
      code: 'drifting',
      badge: 'drifting slightly',
      phrase: `drifting slightly looser lately (${early.toFixed(1)} → ${recent.toFixed(1)} pr)`,
      tone: 'warn',
    };
  }

  // 4. High volatility with flat mean
  if (std > Math.max(8, overall * 0.9)) {
    return {
      code: 'volatile',
      badge: 'inconsistent',
      phrase: 'sharp swings between strong plays and occasional big blunders',
      tone: 'warn',
    };
  }

  // 5. Plateaus
  if (overall <= 6.5) {
    return {
      code: 'solid_plateau',
      badge: 'consistently strong',
      phrase: `steady and reliable around ${recent.toFixed(1)} pr`,
      tone: 'good',
    };
  }
  return {
    code: 'stuck_plateau',
    badge: 'plateaued',
    phrase: `steady around ${recent.toFixed(1)} pr — ready for targeted study to break through`,
    tone: 'neutral',
  };
}

// Compute decision-weighted overall PR and rolling weighted EMA series
export function computeWeightedPrSeries(games) {
  if (!games || games.length === 0) return { weightedAvgPr: null, ema: [], totalDecisions: 0 };
  let sumWeighted = 0;
  let totalDec = 0;
  const ema = [];
  let cur = null;

  for (const g of games) {
    const w = Math.max(1, g.decisions || 10);
    sumWeighted += g.pr * w;
    totalDec += w;
    if (cur === null) {
      cur = g.pr;
    } else {
      // Scale EMA responsiveness by decision count (typical game ~18 decisions -> alpha ~0.35)
      const alpha = Math.min(0.55, Math.max(0.14, 0.35 * (w / 18)));
      cur = alpha * g.pr + (1 - alpha) * cur;
    }
    ema.push(Number(cur.toFixed(2)));
  }

  return {
    weightedAvgPr: totalDec > 0 ? sumWeighted / totalDec : null,
    ema,
    totalDecisions: totalDec,
  };
}

export function buildTutorSummary(store) {
  const { weightedAvgPr, ema, totalDecisions } = computeWeightedPrSeries(store.games);
  const overallTrend = analyzeCurveShape(store.games.map((g) => g.pr));

  const entries = Object.entries(store.cats)
    .filter(([, v]) => v.count >= 2)
    .map(([key, v]) => {
      const meta = CATEGORY_META[key] || { label: key, headline: '', drill: '' };
      const prSeries = (v.history || []).map((loss) => loss * 500);
      const trend = analyzeCurveShape(prSeries);

      // Rank recurring sub-patterns inside this category
      const topSubs = Object.entries(v.sub || {})
        .map(([sKey, sVal]) => ({
          key: sKey,
          label: sVal.label || sKey,
          count: sVal.count,
          totalLoss: sVal.totalLoss,
          drill: SUBPATTERN_DRILLS[sKey] || meta.drill,
        }))
        .sort((a, b) => b.totalLoss - a.totalLoss);

      const recentLoss = v.history.length >= 4
        ? v.history.slice(-Math.min(10, Math.ceil(v.history.length / 2)))
            .reduce((s, x) => s + x, 0) / Math.min(10, Math.ceil(v.history.length / 2))
        : v.totalLoss / v.count;

      return {
        key,
        label: meta.label,
        headline: meta.headline,
        drill: topSubs[0]?.drill || meta.drill,
        topSubs: topSubs.slice(0, 2),
        lastExample: v.examples && v.examples.length > 0 ? v.examples[v.examples.length - 1] : null,
        count: v.count,
        avgLoss: v.totalLoss / v.count,
        pr: (v.totalLoss / v.count) * 500,
        recentPr: recentLoss * 500,
        blunders: v.blunders,
        prSeries,
        trend,
      };
    })
    .sort((a, b) => b.avgLoss - a.avgLoss);

  const weaknesses = entries.filter((e) => e.count >= 3 && e.avgLoss >= 0.016).slice(0, 3);
  const strengths = [...entries]
    .filter((e) => e.count >= 3 && e.avgLoss < 0.015)
    .sort((a, b) => a.avgLoss - b.avgLoss)
    .slice(0, 2);

  return {
    entries,
    weaknesses,
    strengths,
    avgPr: weightedAvgPr,
    ema,
    totalDecisions,
    overallTrend,
    gamesCount: store.games.length,
  };
}

// Main PR Sparkline: faint per-game dots + bold decision-weighted EMA trendline
export function renderPrSparkline(svgEl, games, emaSeries = null) {
  svgEl.innerHTML = '';
  const ns = 'http://www.w3.org/2000/svg';
  const W = 280, H = 68;

  const addLine = (y, dash, stroke = '#e0e0e0') => {
    const l = document.createElementNS(ns, 'line');
    l.setAttribute('x1', '0'); l.setAttribute('x2', String(W));
    l.setAttribute('y1', String(y)); l.setAttribute('y2', String(y));
    l.setAttribute('stroke', stroke);
    if (dash) l.setAttribute('stroke-dasharray', dash);
    svgEl.appendChild(l);
  };

  if (!games || games.length === 0) {
    addLine(H - 14, '3 3');
    return;
  }

  const ema = emaSeries || computeWeightedPrSeries(games).ema;
  const maxPr = Math.max(20, Math.ceil(Math.max(...games.map((g) => g.pr)) / 5) * 5);
  const padL = 22;
  const yOf = (pr) => 8 + (Math.min(pr, maxPr) / maxPr) * (H - 16);
  const xOf = (i) => (games.length === 1 ? padL + (W - padL - 8) / 2 : padL + (i / (games.length - 1)) * (W - padL - 8));

  const addLabel = (y, txt) => {
    const t = document.createElementNS(ns, 'text');
    t.setAttribute('x', String(padL - 4));
    t.setAttribute('y', String(y + 2.5));
    t.setAttribute('fill', '#999999');
    t.setAttribute('font-size', '7.5');
    t.setAttribute('text-anchor', 'end');
    t.textContent = txt;
    svgEl.appendChild(t);
  };

  // Reference lines & Y-axis labels (0 at top, 5 world-class dashed, maxPr at bottom)
  addLine(yOf(5), '3 3', '#d0d0d0');
  addLabel(yOf(0), '0');
  addLabel(yOf(5), '5');
  addLabel(yOf(maxPr), String(maxPr));

  // Faint raw per-game polyline
  const rawPts = games.map((g, i) => `${xOf(i).toFixed(1)},${yOf(g.pr).toFixed(1)}`);
  if (games.length > 1) {
    const rawPoly = document.createElementNS(ns, 'polyline');
    rawPoly.setAttribute('points', rawPts.join(' '));
    rawPoly.setAttribute('fill', 'none');
    rawPoly.setAttribute('stroke', '#cccccc');
    rawPoly.setAttribute('stroke-width', '1.1');
    svgEl.appendChild(rawPoly);
  }

  // Raw per-game dots (sized slightly by decision count)
  games.forEach((g, i) => {
    const r = Math.min(3.4, Math.max(1.8, 1.6 + (g.decisions || 10) / 16));
    const c = document.createElementNS(ns, 'circle');
    c.setAttribute('cx', xOf(i).toFixed(1));
    c.setAttribute('cy', yOf(g.pr).toFixed(1));
    c.setAttribute('r', r.toFixed(1));
    c.setAttribute('fill', g.result > 0 ? '#777777' : '#bbbbbb');
    svgEl.appendChild(c);
  });

  // Crisp bold decision-weighted EMA trendline
  if (ema.length > 1) {
    const emaPts = ema.map((v, i) => `${xOf(i).toFixed(1)},${yOf(v).toFixed(1)}`);
    const emaPoly = document.createElementNS(ns, 'polyline');
    emaPoly.setAttribute('points', emaPts.join(' '));
    emaPoly.setAttribute('fill', 'none');
    emaPoly.setAttribute('stroke', '#222222');
    emaPoly.setAttribute('stroke-width', '2.1');
    svgEl.appendChild(emaPoly);
  }
}

// Tiny inline SVG curve for each category card (smoothed rolling PR)
export function renderMiniCategoryCurve(prSeries) {
  if (!prSeries || prSeries.length < 3) return '';
  const W = 72, H = 20;
  // Smooth with simple 3-point moving average so the curve shape is legible
  const smooth = prSeries.map((_, i) => {
    const lo = Math.max(0, i - 1);
    const hi = Math.min(prSeries.length - 1, i + 1);
    let s = 0;
    for (let k = lo; k <= hi; k++) s += prSeries[k];
    return s / (hi - lo + 1);
  });
  const maxV = Math.max(18, ...smooth);
  const pts = smooth.map((v, i) => {
    const x = 2 + (i / (smooth.length - 1)) * (W - 4);
    const y = 3 + (Math.min(v, maxV) / maxV) * (H - 6); // lower PR = higher up
    return `${x.toFixed(1)},${y.toFixed(1)}`;
  }).join(' ');
  return `<svg class="cat-mini-svg" viewBox="0 0 ${W} ${H}" preserveAspectRatio="none"><polyline points="${pts}" fill="none" stroke="#333333" stroke-width="1.5"/></svg>`;
}

// Inline Bauhaus SVG concept diagrams shown inside expanded Backgammon Insights cards
export function getBgConceptDiagram(catKey) {
  const primeBox = `
    <div class="cat-tpl-box">
      <svg viewBox="0 0 116 64" style="width:104px;height:58px;flex-shrink:0" aria-hidden="true">
        <rect x="2" y="2" width="112" height="60" fill="#fff" stroke="#333" stroke-width="1.5"/>
        <polygon points="10,60 26,60 18,22" fill="#e2e2e2"/>
        <polygon points="28,60 44,60 36,22" fill="#b3b3b3"/>
        <polygon points="46,60 62,60 54,22" fill="#e2e2e2"/>
        <polygon points="64,60 80,60 72,22" fill="#b3b3b3"/>
        <polygon points="82,60 98,60 90,22" fill="#e2e2e2"/>
        <circle cx="54" cy="52" r="6" fill="#2f6e49"/><circle cx="54" cy="40" r="6" fill="#2f6e49"/>
        <circle cx="72" cy="52" r="6" fill="#fff" stroke="#333" stroke-width="1.4"/><circle cx="72" cy="40" r="6" fill="#fff" stroke="#333" stroke-width="1.4"/>
        <circle cx="90" cy="52" r="6" fill="#2f6e49"/><circle cx="90" cy="40" r="6" fill="#2f6e49"/>
        <text x="54" y="15" font-size="8" text-anchor="middle" fill="#2f6e49" font-weight="600">5</text>
        <text x="72" y="15" font-size="8" text-anchor="middle" fill="#666">6</text>
        <text x="90" y="15" font-size="8" text-anchor="middle" fill="#2f6e49" font-weight="600">7</text>
      </svg>
      <p><strong>golden 5-pt &amp; bar-pt (7)</strong>making points 5–7 builds a prime core that traps enemy back checkers and dominates both attack &amp; defense.</p>
    </div>`;

  const shotBox = `
    <div class="cat-tpl-box">
      <svg viewBox="0 0 116 64" style="width:104px;height:58px;flex-shrink:0" aria-hidden="true">
        <rect x="2" y="2" width="112" height="60" fill="#fff" stroke="#333" stroke-width="1.5"/>
        <circle cx="24" cy="48" r="7" fill="#3a3a3a"/>
        <circle cx="88" cy="48" r="7" fill="#fff" stroke="#b9382c" stroke-width="2"/>
        <path d="M 32 42 Q 56 14 82 40" fill="none" stroke="#b9382c" stroke-width="1.8" stroke-dasharray="3 2"/>
        <text x="56" y="20" font-size="8" text-anchor="middle" fill="#b9382c" font-weight="600">1–6 direct (11/36)</text>
      </svg>
      <p><strong>direct shot zone (1–6 pips)</strong>every direct blot gives ~11/36 (31%) hitting rolls. count direct shots before leaving a loose checker.</p>
    </div>`;

  const bearoffBox = `
    <div class="cat-tpl-box">
      <svg viewBox="0 0 116 64" style="width:104px;height:58px;flex-shrink:0" aria-hidden="true">
        <rect x="2" y="2" width="112" height="60" fill="#fff" stroke="#333" stroke-width="1.5"/>
        <rect x="12" y="42" width="12" height="16" fill="#d4d4d4"/>
        <rect x="28" y="34" width="12" height="24" fill="#d4d4d4"/>
        <rect x="44" y="26" width="12" height="32" fill="#2f6e49"/>
        <rect x="60" y="26" width="12" height="32" fill="#2f6e49"/>
        <rect x="76" y="26" width="12" height="32" fill="#2f6e49"/>
        <rect x="92" y="34" width="12" height="24" fill="#2f6e49"/>
        <text x="58" y="16" font-size="8" text-anchor="middle" fill="#2f6e49" font-weight="600">smooth 6–4, light 1–2</text>
      </svg>
      <p><strong>smooth bear-off distribution</strong>keep checkers spread across points 6–4; piling checkers onto 1–2 wastes pips on high rolls.</p>
    </div>`;

  const cubeBox = `
    <div class="cat-tpl-box">
      <svg viewBox="0 0 116 64" style="width:104px;height:58px;flex-shrink:0" aria-hidden="true">
        <rect x="2" y="2" width="112" height="60" fill="#fff" stroke="#333" stroke-width="1.5"/>
        <rect x="10" y="26" width="54" height="12" fill="#e6e6e6"/>
        <rect x="64" y="26" width="22" height="12" fill="#2f6e49"/>
        <rect x="86" y="26" width="20" height="12" fill="#b9382c"/>
        <text x="37" y="21" font-size="7" text-anchor="middle" fill="#666">no dbl</text>
        <text x="75" y="21" font-size="7" text-anchor="middle" fill="#2f6e49" font-weight="600">dbl/take</text>
        <text x="96" y="21" font-size="7" text-anchor="middle" fill="#b9382c" font-weight="600">pass</text>
        <text x="64" y="50" font-size="7" text-anchor="middle" fill="#333">~70%</text>
        <text x="86" y="50" font-size="7" text-anchor="middle" fill="#333">~75%</text>
      </svg>
      <p><strong>doubling window</strong>money game: double around 70% win (earlier in volatile contact), drop past ~75% (adjusted for gammons &amp; match score).</p>
    </div>`;

  if (catKey === 'key_points' || catKey === 'opening') return `<div class="cat-templates">${primeBox}</div>`;
  if (catKey === 'blot_exposure' || catKey === 'missed_hit' || catKey === 'reckless_hit') return `<div class="cat-templates">${shotBox}</div>`;
  if (catKey === 'bearoff') return `<div class="cat-templates">${bearoffBox}</div>`;
  if (catKey === 'cube') return `<div class="cat-templates">${cubeBox}</div>`;
  return '';
}
