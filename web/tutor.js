// Over-time Equity Analysis & Heuristic Mistake-Pattern Tutor (persisted in localStorage)
// Compares structural features of the human's chosen move vs. the TD-Gammon NN's #1 play
// to diagnose recurring weaknesses (hitting, blot safety, key points, primes, bear-off, cube).

const STORAGE_KEY = 'bg_tutor_history_v1';

const CATEGORY_META = {
  opening: {
    label: 'opening play',
    advice: 'review opening responses — focus on making the 5-point, bar-point, or splitting cleanly.',
  },
  missed_hit: {
    label: 'passing up hits',
    advice: 'you tend to play too passively when the engine wants to hit a blot.',
  },
  reckless_hit: {
    label: 'over-aggressive hitting',
    advice: 'you tend to hit when playing quiet/safe is stronger.',
  },
  blot_exposure: {
    label: 'leaving extra blots',
    advice: 'you leave more exposed blots than the engine in contact positions.',
  },
  key_points: {
    label: 'missing key points',
    advice: 'look harder for ways to make your 5-point, bar-point (7), or home-board points.',
  },
  back_checkers: {
    label: 'back-checker timing',
    advice: 'watch your back checkers in the opponent’s home board (escaping vs. anchoring).',
  },
  bearoff: {
    label: 'bear-off & race',
    advice: 'in pure races/bear-offs, minimize wasted pips and clear from the back smoothly.',
  },
  cube: {
    label: 'doubling cube',
    advice: 'tighten your take/drop and double thresholds (check pip race & volatility).',
  },
  general: {
    label: 'positional play',
    advice: 'compare flexibility and builder distribution on quiet middle-game turns.',
  },
};

function defaultStore() {
  return {
    games: [], // [{ ts, pr, decisions, blunders, result, matchTarget }]
    cats: {},  // { [cat]: { count, totalLoss, blunders } }
  };
}

export function loadTutorStore() {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) return defaultStore();
    const parsed = JSON.parse(raw);
    return {
      games: Array.isArray(parsed.games) ? parsed.games : [],
      cats: parsed.cats && typeof parsed.cats === 'object' ? parsed.cats : {},
    };
  } catch {
    return defaultStore();
  }
}

export function saveTutorStore(store) {
  try {
    // Keep last 60 games
    if (store.games.length > 60) store.games = store.games.slice(-60);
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

// Generate a concise, concrete structural explanation of WHY the NN preferred bestSteps over playedSteps
export function explainMoveDifference({ board, plyCount, playedSteps, bestSteps }) {
  if (!bestSteps || bestSteps.length === 0) return '';
  const reasons = [];

  const playedHits = (playedSteps || []).filter((s) => s.hit);
  const bestHits = (bestSteps || []).filter((s) => s.hit);
  if (bestHits.length > playedHits.length) {
    const pts = bestHits.map((s) => s.to).join(', ');
    reasons.push(`passes up a hit on pt ${pts}`);
  } else if (playedHits.length > bestHits.length) {
    reasons.push('unnecessary hit when quiet play is stronger');
  }

  const afterPlayed = applyStepsSimple(board, playedSteps);
  const afterBest = applyStepsSimple(board, bestSteps);

  // Check specific key points made by best move that played move missed
  if (afterBest.pts[5] >= 2 && afterPlayed.pts[5] < 2) {
    reasons.push('misses making the golden 5-pt');
  } else if (afterBest.pts[7] >= 2 && afterPlayed.pts[7] < 2) {
    reasons.push('misses making the bar-pt (7)');
  } else {
    const madeHomeBest = [];
    for (let pt = 1; pt <= 6; pt++) {
      if (afterBest.pts[pt] >= 2 && board.points[pt] < 2 && afterPlayed.pts[pt] < 2) {
        madeHomeBest.push(pt);
      }
    }
    if (madeHomeBest.length > 0) {
      reasons.push(`misses making home pt ${madeHomeBest.join('/')}`);
    }
  }

  // Prime comparison
  const prBest = maxPrime(afterBest.pts);
  const prPlayed = maxPrime(afterPlayed.pts);
  if (prBest >= 3 && prBest > prPlayed) {
    reasons.push(`misses building a ${prBest}-prime`);
  }

  // Blot exposure comparison
  const blotsPlayed = countBlots(afterPlayed.pts);
  const blotsBest = countBlots(afterBest.pts);
  if (blotsPlayed > blotsBest) {
    const diff = blotsPlayed - blotsBest;
    reasons.push(`leaves ${diff} extra blot${diff > 1 ? 's' : ''} (${blotsPlayed} vs ${blotsBest})`);
  }

  // Bear-off / pure race
  if (board.isPureRace || (board.whiteBar === 0 && board.points.slice(7, 25).every((v) => v <= 0))) {
    if (afterBest.wOff > afterPlayed.wOff) {
      reasons.push('misses bearing off a checker');
    } else if (reasons.length === 0) {
      reasons.push('less efficient distribution / pip wastage in race');
    }
  }

  // Back checker escape / anchor
  if (reasons.length === 0 && countBackCheckers(board.points) > 0) {
    const bcBest = countBackCheckers(afterBest.pts);
    const bcPlayed = countBackCheckers(afterPlayed.pts);
    if (bcBest < bcPlayed) reasons.push('better to escape a back checker');
    else if (bcBest > bcPlayed) reasons.push('better to hold your anchor');
  }

  if (reasons.length === 0 && plyCount <= 3) {
    reasons.push('suboptimal opening development');
  }
  if (reasons.length === 0) {
    reasons.push('better builder flexibility & connectivity');
  }

  return reasons.slice(0, 2).join(' · ');
}

// Classify a human checker decision against the NN's #1 best move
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

export function recordDecision(store, category, equityLoss) {
  if (!store.cats[category]) {
    store.cats[category] = { count: 0, totalLoss: 0, blunders: 0 };
  }
  const c = store.cats[category];
  c.count++;
  c.totalLoss += equityLoss;
  if (equityLoss >= 0.08) c.blunders++;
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

export function buildTutorSummary(store) {
  const entries = Object.entries(store.cats)
    .filter(([, v]) => v.count >= 2)
    .map(([key, v]) => ({
      key,
      label: CATEGORY_META[key]?.label || key,
      advice: CATEGORY_META[key]?.advice || '',
      count: v.count,
      avgLoss: v.totalLoss / v.count,
      pr: (v.totalLoss / v.count) * 500,
      blunders: v.blunders,
    }))
    .sort((a, b) => b.avgLoss - a.avgLoss);

  const weaknesses = entries.filter((e) => e.count >= 3 && e.avgLoss >= 0.018).slice(0, 3);
  const strengths = [...entries]
    .filter((e) => e.count >= 3 && e.avgLoss < 0.015)
    .sort((a, b) => a.avgLoss - b.avgLoss)
    .slice(0, 2);

  const avgPr = store.games.length > 0
    ? store.games.reduce((s, g) => s + g.pr, 0) / store.games.length
    : null;

  return { entries, weaknesses, strengths, avgPr, gamesCount: store.games.length };
}

export function renderPrSparkline(svgEl, games) {
  svgEl.innerHTML = '';
  const ns = 'http://www.w3.org/2000/svg';
  const W = 280, H = 64;

  // Reference lines (PR 5 = world class, PR 15 = club)
  const addLine = (y, dash) => {
    const l = document.createElementNS(ns, 'line');
    l.setAttribute('x1', '0'); l.setAttribute('x2', String(W));
    l.setAttribute('y1', String(y)); l.setAttribute('y2', String(y));
    l.setAttribute('stroke', '#d4d4d4');
    if (dash) l.setAttribute('stroke-dasharray', dash);
    svgEl.appendChild(l);
  };
  addLine(H - 12, '3 3');

  if (!games || games.length === 0) return;

  const maxPr = Math.max(20, ...games.map((g) => g.pr));
  const pts = games.map((g, i) => {
    const x = games.length === 1 ? W / 2 : 8 + (i / (games.length - 1)) * (W - 16);
    // Lower PR is BETTER -> plot lower PR higher up!
    const y = 8 + (Math.min(g.pr, maxPr) / maxPr) * (H - 18);
    return `${x.toFixed(1)},${y.toFixed(1)}`;
  });

  const poly = document.createElementNS(ns, 'polyline');
  poly.setAttribute('points', pts.join(' '));
  poly.setAttribute('fill', 'none');
  poly.setAttribute('stroke', '#333333');
  poly.setAttribute('stroke-width', '1.8');
  svgEl.appendChild(poly);

  games.forEach((g, i) => {
    const [x, y] = pts[i].split(',');
    const c = document.createElementNS(ns, 'circle');
    c.setAttribute('cx', x); c.setAttribute('cy', y); c.setAttribute('r', '2.6');
    c.setAttribute('fill', g.result > 0 ? '#333333' : '#999999');
    svgEl.appendChild(c);
  });
}
