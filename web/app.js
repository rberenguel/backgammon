import {
  loadTutorStore,
  resetTutorStore,
  classifyMovePattern,
  diagnoseMoveDifference,
  recordDecision,
  recordCompletedGame,
  buildTutorSummary,
  renderPrSparkline,
  renderMiniCategoryCurve,
  getBgConceptDiagram,
} from './tutor.js';

const els = {
  svg: document.getElementById('bgBoard'),
  matchPill: document.getElementById('matchPill'),
  crawfordPill: document.getElementById('crawfordPill'),
  whitePips: document.getElementById('whitePips'),
  blackPips: document.getElementById('blackPips'),
  coachPillBtn: document.getElementById('coachPillBtn'),
  coachStrip: document.getElementById('coachStrip'),
  coachGradeDot: document.getElementById('coachGradeDot'),
  coachShortText: document.getElementById('coachShortText'),
  prTag: document.getElementById('prTag'),
  undoBtn: document.getElementById('undoBtn'),
  doubleBtn: document.getElementById('doubleBtn'),
  primaryBtn: document.getElementById('primaryBtn'),
  menuBtn: document.getElementById('menuBtn'),
  insightsBtn: document.getElementById('insightsBtn'),
  movesBtn: document.getElementById('movesBtn'),
  cubeModal: document.getElementById('cubeModal'),
  cubeModalTitle: document.getElementById('cubeModalTitle'),
  cubeModalDetail: document.getElementById('cubeModalDetail'),
  takeCubeBtn: document.getElementById('takeCubeBtn'),
  dropCubeBtn: document.getElementById('dropCubeBtn'),
  menuOverlay: document.getElementById('menuOverlay'),
  closeMenuBtn: document.getElementById('closeMenuBtn'),
  levelSeg: document.getElementById('levelSeg'),
  matchSeg: document.getElementById('matchSeg'),
  speedSeg: document.getElementById('speedSeg'),
  autoRollToggle: document.getElementById('autoRollToggle'),
  coachToggle: document.getElementById('coachToggle'),
  hintBtn: document.getElementById('hintBtn'),
  resignBtn: document.getElementById('resignBtn'),
  newMatchBtn: document.getElementById('newMatchBtn'),
  resetHistoryBtn: document.getElementById('resetHistoryBtn'),
  prSparkline: document.getElementById('prSparkline'),
  avgPrLabel: document.getElementById('avgPrLabel'),
  overallTrendNote: document.getElementById('overallTrendNote'),
  gamesPlayedLabel: document.getElementById('gamesPlayedLabel'),
  tutorNotes: document.getElementById('tutorNotes'),
  categoryBars: document.getElementById('categoryBars'),
  drawerPr: document.getElementById('drawerPr'),
  exportBgBtn: document.getElementById('exportBgBtn'),
  reviewBoard: document.getElementById('bgReviewBoard'),
  coachDetailBox: document.getElementById('coachDetailBox'),
  moveLog: document.getElementById('moveLog'),
};

const worker = new Worker('./worker.js', { type: 'module' });

let reqId = 0;
let board = null;
let previewBoard = null;
let dice = null;
let diceOwner = 1; // 1=White (right), -1=Black (left) — stays with roller until next roll!
let legalMoves = [];
let coachData = null;
let chosenSteps = [];
let selectedFrom = null;
let phase = 'waitRoll'; // 'waitRoll' | 'humanMove' | 'aiThink' | 'aiAnim' | 'cubeOffer' | 'gameOver'
let gamePlyCount = 0;
let lastAiDestPts = new Set(); // points where AI just landed checkers
let autoRollPending = false;
let pausedForCube = false;

// AI step-by-step checker animation state
const SPEED_PRESETS = {
  slow:   { diceBeat: 650, stepMs: 520, gapMs: 220, postPause: 760 },
  normal: { diceBeat: 420, stepMs: 360, gapMs: 140, postPause: 540 },
  fast:   { diceBeat: 180, stepMs: 170, gapMs: 60,  postPause: 260 },
};
let animSpeed = localStorage.getItem('bg_anim_speed') || 'normal';
if (!SPEED_PRESETS[animSpeed]) animSpeed = 'normal';
let animToken = 0;
let activeAnim = null; // { fromX, fromY, toX, toY, t, isWhite, hitAnim?: { fromX, fromY, toX, toY } }
let aiDiceUsed = 0;

// Settings
let aiLevel = 4;
let matchTarget = 5;
let autoRoll = true;
let coachEnabled = true;

// Persistent Tutor store
let tutorStore = loadTutorStore();
let whiteScore = 0;
let blackScore = 0;
let cubeValue = 1;
let cubeOwner = 0; // 0=center, 1=White, -1=Black
let isCrawford = false;
let whiteCanDouble = true;
let blackCanDouble = true;
let matchWinner = 0;
let pendingAiCube = null;

// Performance Rating (XG / Galaxy scale: avg_loss * 500)
// Track both per-game PR (recorded on each completed game) and cumulative match PR
let gameEqLoss = 0;
let gameDecisions = 0;
let gameBlunders = 0;
let totalEqLoss = 0;
let gradedDecisions = 0;
let blunderCount = 0;

function cloneBoard(b) {
  return { ...b, points: [...b.points] };
}

function fmtPt(pt, player) {
  if (player === 1) return pt === 25 ? 'bar' : pt === 0 ? 'off' : String(pt);
  return pt === 0 ? 'bar' : pt === 25 ? 'off' : String(pt);
}

function fmtSeq(steps, player) {
  if (!steps || steps.length === 0) return 'danced';
  return steps.map((s) => `${fmtPt(s.from, player)}/${fmtPt(s.to, player)}${s.hit ? '*' : ''}`).join(' ');
}

function currentGamePR() {
  return gameDecisions > 0 ? (gameEqLoss / gameDecisions) * 500 : null;
}

function currentPR() {
  return gradedDecisions > 0 ? (totalEqLoss / gradedDecisions) * 500 : null;
}

function updatePrUI() {
  const gpr = currentGamePR();
  els.prTag.textContent = gpr === null ? 'PR —' : `PR ${gpr.toFixed(1)}`;
  els.drawerPr.textContent = gpr === null ? 'PR —' : `PR ${gpr.toFixed(1)} (${gameDecisions})`;
}

function applyStepLocally(b, step) {
  const nb = cloneBoard(b);
  if (step.from === 25) nb.whiteBar--;
  else nb.points[step.from]--;

  if (step.to === 0) {
    nb.whiteOff++;
  } else {
    if (nb.points[step.to] === -1) {
      nb.points[step.to] = 1;
      nb.blackBar++;
    } else {
      nb.points[step.to]++;
    }
  }
  return nb;
}

function boardsMatch(a, b) {
  if (a.whiteBar !== b.whiteBar || a.blackBar !== b.blackBar) return false;
  if (a.whiteOff !== b.whiteOff || a.blackOff !== b.blackOff) return false;
  for (let i = 1; i <= 24; i++) if (a.points[i] !== b.points[i]) return false;
  return true;
}

function computePreviewBoard() {
  let b = cloneBoard(board);
  for (const st of chosenSteps) b = applyStepLocally(b, st);
  return b;
}

function getValidNextSteps() {
  const b = previewBoard;
  const allDice = dice[0] === dice[1] ? [dice[0], dice[0], dice[0], dice[0]] : [dice[0], dice[1]];
  const remainingDice = [...allDice];
  for (const st of chosenSteps) {
    const idx = remainingDice.indexOf(st.die);
    if (idx !== -1) remainingDice.splice(idx, 1);
  }

  const targetEndBoards = legalMoves.map((seq) => {
    let eb = cloneBoard(board);
    for (const st of seq.steps) eb = applyStepLocally(eb, st);
    return { index: seq.index, endBoard: eb, totalSteps: seq.steps.length };
  });

  const exactMatch = targetEndBoards.find((t) => boardsMatch(b, t.endBoard));
  if (exactMatch && chosenSteps.length === exactMatch.totalSteps) {
    return { map: new Map(), completedMoveIndex: exactMatch.index, remainingDice };
  }

  const canReachAny = (curB, remDice) => {
    if (targetEndBoards.some((t) => boardsMatch(curB, t.endBoard))) return true;
    if (remDice.length === 0) return false;
    const uq = [...new Set(remDice)];
    for (const d of uq) {
      const nextRem = [...remDice];
      nextRem.splice(nextRem.indexOf(d), 1);
      const srcs = curB.whiteBar > 0 ? [25] : [];
      if (srcs.length === 0) for (let pt = 1; pt <= 24; pt++) if (curB.points[pt] > 0) srcs.push(pt);
      const inHome = curB.whiteBar === 0 && curB.points.slice(7, 25).every((v) => v <= 0);
      let highest = 0;
      if (inHome) for (let pt = 6; pt >= 1; pt--) if (curB.points[pt] > 0) { highest = pt; break; }

      for (const from of srcs) {
        let to = from === 25 ? 25 - d : from - d;
        if (to <= 0) {
          if (!inHome) continue;
          if (to < 0 && from !== highest) continue;
          to = 0;
        } else if (curB.points[to] <= -2) continue;
        if (canReachAny(applyStepLocally(curB, { from, to, die: d }), nextRem)) return true;
      }
    }
    return false;
  };

  const map = new Map();
  const inHome = b.whiteBar === 0 && b.points.slice(7, 25).every((v) => v <= 0);
  let highest = 0;
  if (inHome) for (let pt = 6; pt >= 1; pt--) if (b.points[pt] > 0) { highest = pt; break; }
  const srcs = b.whiteBar > 0 ? [25] : [];
  if (srcs.length === 0) for (let pt = 1; pt <= 24; pt++) if (b.points[pt] > 0) srcs.push(pt);

  // Helper: try chaining 1..N dice on the SAME checker starting at `from`
  // Returns list of { to, label, steps[] } (single-die + combined multi-die moves including doubles!)
  const exploreSameChecker = (origFrom, curPos, curB, remDice, chainSteps) => {
    const uq = [...new Set(remDice)];
    const curInHome = curB.whiteBar === 0 && curB.points.slice(7, 25).every((v) => v <= 0);
    let curHighest = 0;
    if (curInHome) for (let pt = 6; pt >= 1; pt--) if (curB.points[pt] > 0) { curHighest = pt; break; }

    for (const d of uq) {
      let to = curPos === 25 ? 25 - d : curPos - d;
      if (to <= 0) {
        if (!curInHome) continue;
        if (to < 0 && curPos !== curHighest) continue;
        to = 0;
      } else if (curB.points[to] <= -2) {
        continue;
      }

      const step = { from: curPos, to, die: d, hit: to > 0 && curB.points[to] === -1 };
      const nb = applyStepLocally(curB, step);
      const nextRem = [...remDice];
      nextRem.splice(nextRem.indexOf(d), 1);
      const nextChain = [...chainSteps, step];

      if (canReachAny(nb, nextRem)) {
        if (!map.has(origFrom)) map.set(origFrom, []);
        const destList = map.get(origFrom);
        const totalPips = nextChain.reduce((acc, s) => acc + s.die, 0);
        // Only record one canonical chain per destination `to` (preferring shorter chain, then existing)
        if (!destList.some((x) => x.to === to)) {
          destList.push({ from: origFrom, to, die: totalPips, steps: nextChain });
        }
        // Continue chaining on the SAME checker if it didn't bear off and dice remain
        if (to > 0 && nextRem.length > 0) {
          exploreSameChecker(origFrom, to, nb, nextRem, nextChain);
        }
      }
    }
  };

  for (const from of srcs) {
    exploreSameChecker(from, from, b, remainingDice, []);
  }
  return { map, completedMoveIndex: exactMatch ? exactMatch.index : -1, remainingDice };
}

function renderBgReviewBoard({ snapBoard, playedSteps = [], bestSteps = [], player = 1 }) {
  const svg = els.reviewBoard;
  if (!svg || !snapBoard) return;
  svg.innerHTML = '';
  const ns = 'http://www.w3.org/2000/svg';
  const el = (tag, attrs = {}) => {
    const n = document.createElementNS(ns, tag);
    for (const [k, v] of Object.entries(attrs)) n.setAttribute(k, String(v));
    return n;
  };
  const W = 440, H = 270, border = 2, trayW = 20, barW = 22;
  const halfW = (W - border * 2 - trayW - barW) / 2;
  const ptW = halfW / 6, triH = 104, R = 10;
  const topY = border, botY = H - border;
  const trayX = border, leftX = trayX + trayW, barX = leftX + halfW, rightX = barX + barW;
  const barCx = barX + barW / 2;

  svg.appendChild(el('rect', { x: 1, y: 1, width: W - 2, height: H - 2, rx: 1, fill: '#ffffff', stroke: '#333333', 'stroke-width': 2 }));
  svg.appendChild(el('line', { x1: leftX, y1: topY, x2: leftX, y2: botY, stroke: '#dcdcdc', 'stroke-width': 1 }));
  svg.appendChild(el('line', { x1: barX, y1: topY, x2: barX, y2: botY, stroke: '#dcdcdc', 'stroke-width': 1 }));
  svg.appendChild(el('line', { x1: rightX, y1: topY, x2: rightX, y2: botY, stroke: '#dcdcdc', 'stroke-width': 1 }));

  const pointGeom = (pt) => {
    if (pt >= 19 && pt <= 24) return { x: leftX + (24 - pt + 0.5) * ptW, isTop: true };
    if (pt >= 13 && pt <= 18) return { x: rightX + (18 - pt + 0.5) * ptW, isTop: true };
    if (pt >= 7 && pt <= 12)  return { x: rightX + (pt - 7 + 0.5) * ptW, isTop: false };
    return { x: leftX + (pt - 1 + 0.5) * ptW, isTop: false };
  };

  for (let pt = 1; pt <= 24; pt++) {
    const { x, isTop } = pointGeom(pt);
    const yBase = isTop ? topY : botY;
    const yTip = isTop ? topY + triH : botY - triH;
    svg.appendChild(el('polygon', {
      points: `${x - ptW * 0.44},${yBase} ${x + ptW * 0.44},${yBase} ${x},${yTip}`,
      fill: pt % 2 === 0 ? '#bdbdbd' : '#e6e6e6',
    }));
  }

  for (let pt = 1; pt <= 24; pt++) {
    const val = snapBoard.points[pt];
    if (!val) continue;
    const cnt = Math.abs(val), isW = val > 0;
    const { x, isTop } = pointGeom(pt);
    const maxDraw = Math.min(cnt, 5), stepY = cnt > 5 ? 17 : 20;
    for (let i = 0; i < maxDraw; i++) {
      const cy = isTop ? topY + R + 2 + i * stepY : botY - R - 2 - i * stepY;
      svg.appendChild(el('circle', {
        cx: x, cy, r: R,
        fill: isW ? '#ffffff' : '#3a3a3a',
        stroke: isW ? '#4a4a4a' : '#3a3a3a', 'stroke-width': 1.2,
      }));
      if (i === maxDraw - 1 && cnt > 5) {
        const t = el('text', { x, y: cy + 0.5, fill: isW ? '#333' : '#fff', 'font-size': 8.5, 'text-anchor': 'middle', 'dominant-baseline': 'central' });
        t.textContent = String(cnt);
        svg.appendChild(t);
      }
    }
  }
  for (let i = 0; i < Math.min(snapBoard.whiteBar || 0, 3); i++) {
    svg.appendChild(el('circle', { cx: barCx, cy: 100 - i * 18, r: R - 1, fill: '#ffffff', stroke: '#4a4a4a', 'stroke-width': 1.2 }));
  }
  for (let i = 0; i < Math.min(snapBoard.blackBar || 0, 3); i++) {
    svg.appendChild(el('circle', { cx: barCx, cy: 170 + i * 18, r: R - 1, fill: '#3a3a3a' }));
  }

  // Helper to get anchor coordinate for step arrows
  const ptAnchor = (pt, p) => {
    if (p === 1 && pt === 25) return { x: barCx, y: 100 };
    if (p === -1 && pt === 0) return { x: barCx, y: 170 };
    if (p === 1 && pt === 0) return { x: trayX + trayW / 2, y: botY - 24 };
    if (p === -1 && pt === 25) return { x: trayX + trayW / 2, y: topY + 24 };
    const { x, isTop } = pointGeom(pt);
    return { x, y: isTop ? topY + 34 : botY - 34 };
  };

  const drawArrows = (steps, color, dashed) => {
    (steps || []).forEach((s) => {
      const a = ptAnchor(s.from, player), b = ptAnchor(s.to, player);
      const mx = (a.x + b.x) / 2, my = (a.y + b.y) / 2 - 14;
      svg.appendChild(el('path', {
        d: `M ${a.x.toFixed(1)} ${a.y.toFixed(1)} Q ${mx.toFixed(1)} ${my.toFixed(1)} ${b.x.toFixed(1)} ${b.y.toFixed(1)}`,
        fill: 'none', stroke: color, 'stroke-width': dashed ? 1.8 : 2.4,
        'stroke-dasharray': dashed ? '4 2.5' : 'none', 'stroke-linecap': 'round',
      }));
      svg.appendChild(el('circle', { cx: b.x, cy: b.y, r: dashed ? 3.5 : 4.5, fill: color }));
    });
  };

  // Dashed terracotta = played move, solid green = recommended #1 best move!
  if (bestSteps && bestSteps.length > 0) {
    drawArrows(playedSteps, '#b9382c', true);
    drawArrows(bestSteps, '#2f6e49', false);
  } else {
    drawArrows(playedSteps, '#444444', false);
  }
}

function logMove(who, d1, d2, steps, annotation = null, snapshot = null) {
  const row = document.createElement('div');
  let cls = 'log-row';
  if (who === 'B') cls += ' ai-row';
  const moveStr = fmtSeq(steps, who === 'W' ? 1 : -1);

  if (annotation && who === 'W') {
    cls += ` ${annotation.logCls}`;
    const eqStr = `${annotation.eq >= 0 ? '+' : ''}${annotation.eq.toFixed(3)}`;
    const mark = annotation.loss < 0.015 ? '✓' : annotation.loss < 0.085 ? '?!' : annotation.loss < 0.14 ? '?' : '??';
    const lossStr = annotation.loss < 0.001 ? '' : ` −${annotation.loss.toFixed(3)}`;
    row.innerHTML = `<strong>W (${d1}-${d2}):</strong> ${moveStr} <span style="float:right">[${eqStr}${lossStr} ${mark}]</span>`;
    if (annotation.bestStr && annotation.loss >= 0.045) {
      const sub = document.createElement('span');
      sub.className = 'log-best';
      sub.textContent = `↳ best: ${annotation.bestStr}`;
      row.appendChild(sub);
      if (annotation.why) {
        const why = document.createElement('span');
        why.className = 'log-why';
        why.textContent = `why: ${annotation.why}`;
        row.appendChild(why);
      }
    }
  } else if (annotation && who === 'B') {
    const eqStr = `${annotation.eq >= 0 ? '+' : ''}${annotation.eq.toFixed(3)}`;
    row.innerHTML = `<strong>B (${d1}-${d2}):</strong> ${moveStr} <span style="float:right">[${eqStr}]</span>`;
  } else {
    row.textContent = `${who} (${d1}-${d2}): ${moveStr}`;
  }
  row.className = cls;
  if (snapshot) {
    row.addEventListener('click', () => {
      els.moveLog.querySelectorAll('.log-row.selected').forEach((r) => r.classList.remove('selected'));
      row.classList.add('selected');
      renderBgReviewBoard(snapshot);
      els.coachDetailBox.innerHTML = snapshot.detailHtml || `${who} (${d1}-${d2}): ${moveStr}`;
    });
  }
  els.moveLog.prepend(row);
}

function gradeHumanPlay(moveIndex) {
  if (!coachData) return null;
  const bestEq = coachData.bestEquity;
  const playedEq = coachData.moveEquities[moveIndex] ?? bestEq;
  const loss = Math.max(0, bestEq - playedEq);
  const playedSteps = legalMoves[moveIndex]?.steps;
  const bestSteps = legalMoves[coachData.bestIndex]?.steps;
  const bestStr = fmtSeq(bestSteps, 1);
  const playedStr = fmtSeq(playedSteps, 1);

  const diag = (moveIndex !== coachData.bestIndex && loss >= 0.035)
    ? diagnoseMoveDifference({ board, plyCount: gamePlyCount, playedSteps, bestSteps })
    : { text: '', tags: [] };
  const why = loss >= 0.045 ? diag.text : '';

  if (legalMoves.length > 1) {
    gameEqLoss += loss;
    gameDecisions++;
    if (loss >= 0.14) gameBlunders++;
    totalEqLoss += loss;
    gradedDecisions++;
    if (loss >= 0.14) blunderCount++;
    updatePrUI();

    // Classify pattern & persist into over-time Super Coach store
    const cat = classifyMovePattern({
      board,
      plyCount: gamePlyCount,
      playedSteps,
      bestSteps,
    });
    const example = (moveIndex !== coachData.bestIndex && loss >= 0.045)
      ? {
          dice: `${dice[0]}-${dice[1]}`,
          played: playedStr,
          best: bestStr,
          loss: Number(loss.toFixed(3)),
          why: diag.text,
        }
      : null;
    recordDecision(tutorStore, cat, loss, { tags: diag.tags, example });
  }

  let label = 'best';
  let dotCls = 'great';
  let logCls = 'err-great';
  if (moveIndex === coachData.bestIndex || loss < 0.015) {
    label = moveIndex === coachData.bestIndex ? 'best' : 'great';
  } else if (loss < 0.045) {
    label = 'good'; dotCls = 'good';
  } else if (loss < 0.085) {
    label = 'inaccuracy'; dotCls = 'inacc'; logCls = 'err-inacc';
  } else if (loss < 0.14) {
    label = 'mistake'; dotCls = 'mist'; logCls = 'err-mist';
  } else {
    label = 'blunder'; dotCls = 'blund'; logCls = 'err-blund';
  }

  const eqStr = `${playedEq >= 0 ? '+' : ''}${playedEq.toFixed(2)}`;

  if (coachEnabled) {
    els.coachGradeDot.className = `grade-dot ${dotCls}`;
    els.coachShortText.textContent =
      (moveIndex === coachData.bestIndex || loss < 0.015)
        ? `${label} (${eqStr})`
        : `${label} −${loss.toFixed(2)} · best ${bestStr}${why ? ` (${why})` : ''}`;
    els.coachDetailBox.innerHTML =
      `<strong>${label}</strong> (eq ${eqStr}, loss −${loss.toFixed(3)}). ` +
      (moveIndex === coachData.bestIndex
        ? 'matched engine #1.'
        : `best: <strong>${bestStr}</strong> (${bestEq >= 0 ? '+' : ''}${bestEq.toFixed(3)}).${why ? ` <em>${why}.</em>` : ''}`);
  }

  return { eq: playedEq, loss, bestStr: moveIndex === coachData.bestIndex ? null : bestStr, why, logCls };
}

function updateHUD() {
  if (!board) return;
  const b = previewBoard || board;
  els.whitePips.textContent = b.whitePips;
  els.blackPips.textContent = b.blackPips;
  els.matchPill.textContent = matchTarget > 0 ? `M${matchTarget} · ${whiteScore}–${blackScore}` : `Money · ${whiteScore}–${blackScore}`;
  els.crawfordPill.classList.toggle('hidden', !isCrawford);
  els.undoBtn.disabled = !(phase === 'humanMove' && chosenSteps.length > 0);
  els.doubleBtn.classList.toggle('hidden', !(phase === 'waitRoll' && board.turn === 1 && whiteCanDouble));
  if (els.resignBtn) els.resignBtn.disabled = (phase === 'gameOver' || !board);

  if (phase === 'waitRoll') {
    els.primaryBtn.textContent = 'roll';
    els.primaryBtn.disabled = board.turn !== 1;
  } else if (phase === 'humanMove') {
    const { completedMoveIndex } = getValidNextSteps();
    els.primaryBtn.textContent = 'done';
    els.primaryBtn.disabled = completedMoveIndex < 0;
  } else if (phase === 'aiThink' || phase === 'aiAnim') {
    els.primaryBtn.textContent = '…';
    els.primaryBtn.disabled = true;
  } else if (phase === 'gameOver') {
    els.primaryBtn.textContent = matchWinner !== 0 ? 'new' : 'next';
    els.primaryBtn.disabled = false;
  } else {
    els.primaryBtn.disabled = true;
  }

  renderBoard();
}

// Flat Minimalist "Backgammon Machine" SVG Renderer (always bear off BOTTOM-LEFT!)
function renderBoard() {
  const b = previewBoard || board;
  if (!b) return;
  const svg = els.svg;
  svg.innerHTML = '';

  const ns = 'http://www.w3.org/2000/svg';
  const el = (tag, attrs = {}) => {
    const node = document.createElementNS(ns, tag);
    for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, String(v));
    return node;
  };

  // Clean flat geometry (880 x 540): Left bear-off tray + Left half + Hairline bar + Right half
  const W = 880, H = 540;
  const border = 3;
  const trayW = 42;
  const barW = 46;
  const halfW = (W - border * 2 - trayW - barW) / 2; // 393
  const ptW = halfW / 6; // 65.5
  const topY = border;
  const botY = H - border;
  const triH = 216;

  const trayX  = border;
  const leftX  = trayX + trayW;
  const barX   = leftX + halfW;
  const rightX = barX + barW;

  // Pure white board with crisp dark-charcoal border (ultra-subtle 1px corner radius)
  svg.appendChild(el('rect', { x: 1.5, y: 1.5, width: W - 3, height: H - 3, rx: 1, fill: '#ffffff', stroke: '#333333', 'stroke-width': 3 }));

  // Hairline dividers for left bear-off tray & center bar
  svg.appendChild(el('line', { x1: leftX, y1: topY, x2: leftX, y2: botY, stroke: '#d8d8d8', 'stroke-width': 1.2 }));
  svg.appendChild(el('line', { x1: barX, y1: topY, x2: barX, y2: botY, stroke: '#d8d8d8', 'stroke-width': 1.2 }));
  svg.appendChild(el('line', { x1: rightX, y1: topY, x2: rightX, y2: botY, stroke: '#d8d8d8', 'stroke-width': 1.2 }));

  // Clockwise geometry: YOU (White) ALWAYS bear off BOTTOM-LEFT!
  const pointGeom = (pt) => {
    if (pt >= 19 && pt <= 24) return { x: leftX + (24 - pt + 0.5) * ptW, isTop: true };
    if (pt >= 13 && pt <= 18) return { x: rightX + (18 - pt + 0.5) * ptW, isTop: true };
    if (pt >= 7 && pt <= 12)  return { x: rightX + (pt - 7 + 0.5) * ptW, isTop: false };
    return { x: leftX + (pt - 1 + 0.5) * ptW, isTop: false };
  };

  let validMap = new Map();
  let destSteps = [];
  let remDice = [];
  if (phase === 'humanMove') {
    const info = getValidNextSteps();
    validMap = info.map;
    remDice = info.remainingDice;
    if (selectedFrom !== null && validMap.has(selectedFrom)) {
      destSteps = validMap.get(selectedFrom);
    }
  }

  // 24 Flat Light-Gray / Medium-Gray Triangles
  for (let pt = 1; pt <= 24; pt++) {
    const { x, isTop } = pointGeom(pt);
    const x1 = x - ptW * 0.44;
    const x2 = x + ptW * 0.44;
    const yBase = isTop ? topY : botY;
    const yTip = isTop ? topY + triH : botY - triH;
    const fill = pt % 2 === 0 ? '#b3b3b3' : '#e2e2e2';

    const isSrc = validMap.has(pt);
    const dstMatch = destSteps.find((s) => s.to === pt);

    const tri = el('polygon', {
      points: `${x1},${yBase} ${x2},${yBase} ${x},${yTip}`,
      fill,
      stroke: dstMatch ? '#222222' : (selectedFrom === pt ? '#222222' : 'none'),
      'stroke-width': dstMatch || selectedFrom === pt ? 2.2 : 0,
      'stroke-dasharray': dstMatch ? '4 3' : 'none',
      class: isSrc || dstMatch ? 'clickable' : '',
    });
    if (isSrc || dstMatch) tri.addEventListener('click', () => onPointClick(pt));
    svg.appendChild(tri);

    if (dstMatch) {
      const by = isTop ? topY + triH - 16 : botY - triH + 16;
      const dot = el('circle', {
        cx: x, cy: by, r: 12,
        fill: '#333333', stroke: '#ffffff', 'stroke-width': 2,
        class: 'clickable',
      });
      dot.addEventListener('click', () => onPointClick(pt));
      svg.appendChild(dot);

      const dTxt = el('text', {
        x, y: by + 0.5, fill: '#ffffff', 'font-size': 11, 'font-weight': 500,
        'text-anchor': 'middle', 'dominant-baseline': 'central', 'pointer-events': 'none',
      });
      dTxt.textContent = String(dstMatch.die);
      svg.appendChild(dTxt);
    }
  }

  // Pure Flat Checkers (White with thin dark stroke vs Solid dark charcoal)
  const R = 21;
  const drawChecker = (cx, cy, isWhite, selected, clickable, onClick, badgeCount = 0, aiMovedHere = false) => {
    const g = el('g', { class: clickable ? 'clickable' : '' });
    if (clickable && onClick) g.addEventListener('click', onClick);
    g.appendChild(el('circle', {
      cx, cy, r: R,
      fill: isWhite ? '#ffffff' : '#3a3a3a',
      stroke: selected ? '#111111' : (isWhite ? '#4a4a4a' : '#3a3a3a'),
      'stroke-width': selected ? 3.2 : 1.5,
    }));
    if (badgeCount > 5) {
      const t = el('text', {
        x: cx, y: cy + 0.5,
        fill: isWhite ? '#333333' : '#ffffff',
        'font-size': 13, 'font-weight': 400,
        'text-anchor': 'middle', 'dominant-baseline': 'central',
      });
      t.textContent = String(badgeCount);
      g.appendChild(t);
    } else if (aiMovedHere && !isWhite) {
      // Crisp minimal white dot marking where AI just landed
      g.appendChild(el('circle', { cx, cy, r: 4, fill: '#ffffff', 'pointer-events': 'none' }));
    }
    svg.appendChild(g);
  };

  for (let pt = 1; pt <= 24; pt++) {
    const val = b.points[pt];
    if (val === 0) continue;
    const count = Math.abs(val);
    const isWhite = val > 0;
    const { x, isTop } = pointGeom(pt);
    const maxDraw = Math.min(count, 5);
    const stepY = count > 5 ? 36 : 42;
    const isSrc = validMap.has(pt);
    const dstMatch = destSteps.find((s) => s.to === pt);

    for (let i = 0; i < maxDraw; i++) {
      const cy = isTop ? topY + R + 3 + i * stepY : botY - R - 3 - i * stepY;
      const isTopOne = i === maxDraw - 1;
      drawChecker(
        x, cy, isWhite,
        selectedFrom === pt && isTopOne,
        isSrc || Boolean(dstMatch),
        () => onPointClick(pt),
        isTopOne ? count : 0,
        isTopOne && lastAiDestPts.has(pt)
      );
    }
  }

  // Bar Checkers
  const barCx = barX + barW / 2;
  for (let i = 0; i < Math.min(b.whiteBar, 4); i++) {
    const cy = 205 - i * 36;
    drawChecker(barCx, cy, true, selectedFrom === 25, validMap.has(25), () => onPointClick(25), i === 3 ? b.whiteBar : 0);
  }
  for (let i = 0; i < Math.min(b.blackBar, 4); i++) {
    const cy = 335 + i * 36;
    drawChecker(barCx, cy, false, false, false, null, i === 3 ? b.blackBar : 0);
  }

  // Minimalist Doubling Cube on the Center Bar (tap to double when legal!)
  if (!isCrawford) {
    const cs = 32;
    const cx = barCx - cs / 2;
    let cy = H / 2 - cs / 2;
    if (cubeOwner === 1) cy = botY - cs - 24;
    else if (cubeOwner === -1) cy = topY + 24;

    const canTapDouble = phase === 'waitRoll' && board.turn === 1 && whiteCanDouble;
    const cg = el('g', { class: canTapDouble ? 'clickable' : '' });
    if (canTapDouble) cg.addEventListener('click', offerHumanDouble);
    cg.appendChild(el('rect', {
      x: cx, y: cy, width: cs, height: cs, rx: 4,
      fill: '#ffffff',
      stroke: canTapDouble ? '#111111' : '#888888',
      'stroke-width': canTapDouble ? 2.5 : 1.3,
    }));
    const ct = el('text', {
      x: barCx, y: cy + cs / 2 + 0.5,
      fill: '#333333', 'font-size': 13, 'font-weight': 500,
      'text-anchor': 'middle', 'dominant-baseline': 'central',
    });
    ct.textContent = String(cubeValue === 1 ? 64 : cubeValue);
    cg.appendChild(ct);
    svg.appendChild(cg);
  }

  // Minimalist Left Bear-Off Tray (White BOTTOM-LEFT, Black TOP-LEFT)
  const canBearOff = destSteps.some((s) => s.to === 0);
  const wTray = el('rect', {
    x: trayX + 4, y: H / 2 + 8, width: trayW - 8, height: botY - H / 2 - 12,
    fill: canBearOff ? '#f0f0f0' : 'transparent',
    stroke: canBearOff ? '#222222' : '#e5e5e5',
    'stroke-width': canBearOff ? 2 : 1,
    'stroke-dasharray': canBearOff ? '4 3' : 'none',
    class: canBearOff ? 'clickable' : '',
  });
  if (canBearOff) wTray.addEventListener('click', () => onPointClick(0));
  svg.appendChild(wTray);

  for (let i = 0; i < b.whiteOff; i++) {
    svg.appendChild(el('rect', {
      x: trayX + 8, y: botY - 12 - i * 12, width: trayW - 16, height: 8,
      fill: '#ffffff', stroke: '#4a4a4a', 'stroke-width': 1.2, 'pointer-events': 'none',
    }));
  }
  for (let i = 0; i < b.blackOff; i++) {
    svg.appendChild(el('rect', {
      x: trayX + 8, y: topY + 6 + i * 12, width: trayW - 16, height: 8,
      fill: '#3a3a3a',
    }));
  }

  // Tappable dice area:
  //   - When genuinely waiting for human to roll (not during an active auto-roll transition)
  //   - When move is complete: tap your dice to pick them up & confirm turn!
  const canTapRoll = phase === 'waitRoll' && board.turn === 1 && !autoRollPending;
  const canTapConfirm = phase === 'humanMove' && getValidNextSteps().completedMoveIndex >= 0;

  if (canTapRoll) {
    const rx = rightX + halfW / 2;
    const ry = H / 2;
    const hitBox = el('g', { class: 'clickable' });
    hitBox.addEventListener('click', startTurnRoll);
    hitBox.appendChild(el('rect', {
      x: rx - 82, y: ry - 26, width: 164, height: 52, rx: 6,
      fill: 'rgba(255,255,255,0.85)', stroke: '#b8b8b8', 'stroke-width': 1.2,
      'stroke-dasharray': '4 3',
    }));
    const lbl = el('text', {
      x: rx, y: ry + 1, fill: '#666666', 'font-size': 14, 'font-weight': 300,
      'text-anchor': 'middle', 'dominant-baseline': 'central', 'pointer-events': 'none',
    });
    lbl.textContent = pausedForCube ? 'roll or double' : 'tap to roll';
    hitBox.appendChild(lbl);
    svg.appendChild(hitBox);
  }

  // Flat Crisp Dice floating in the open middle of the felt (exact Backgammon Machine style!)
  if (dice && !canTapRoll) {
    const all = dice[0] === dice[1] ? [dice[0], dice[0], dice[0], dice[0]] : [dice[0], dice[1]];
    const remCopy = phase === 'humanMove' ? [...remDice] : [...all];
    const isWhiteDice = diceOwner === 1;
    const baseX = isWhiteDice ? rightX + halfW / 2 : leftX + halfW / 2;
    const spacing = 44;
    const startX = baseX - ((all.length - 1) * spacing) / 2;

    const diceGroup = el('g', { class: canTapConfirm ? 'clickable' : '' });
    if (canTapConfirm) diceGroup.addEventListener('click', confirmHumanMove);

    all.forEach((val, idx) => {
      let used = false;
      if (phase === 'humanMove') {
        const rIdx = remCopy.indexOf(val);
        if (rIdx !== -1) remCopy.splice(rIdx, 1);
        else used = true;
      } else if (phase === 'aiAnim') {
        used = idx < aiDiceUsed;
      }

      const dx = startX + idx * spacing - 18;
      const dy = H / 2 - 18;
      const dg = el('g', { opacity: used ? (canTapConfirm ? 0.65 : 0.28) : 1 });
      dg.appendChild(el('rect', {
        x: dx, y: dy, width: 36, height: 36, rx: 5,
        fill: isWhiteDice ? '#ffffff' : '#3a3a3a',
        stroke: canTapConfirm ? '#111111' : '#3a3a3a',
        'stroke-width': canTapConfirm ? 2.4 : 1.8,
      }));
      const pipCoords = {
        1: [[18, 18]],
        2: [[10, 10], [26, 26]],
        3: [[10, 10], [18, 18], [26, 26]],
        4: [[10, 10], [26, 10], [10, 26], [26, 26]],
        5: [[10, 10], [26, 10], [18, 18], [10, 26], [26, 26]],
        6: [[10, 9], [26, 9], [10, 18], [26, 18], [10, 27], [26, 27]],
      }[val] || [];
      pipCoords.forEach(([px, py]) => {
        dg.appendChild(el('circle', {
          cx: dx + px, cy: dy + py, r: 3.1,
          fill: isWhiteDice ? '#3a3a3a' : '#ffffff',
        }));
      });
      diceGroup.appendChild(dg);
    });
    svg.appendChild(diceGroup);
  }

  // Smoothly animated floating checker(s) during AI step playback
  if (activeAnim) {
    const ease = 1 - Math.pow(1 - activeAnim.t, 3);
    const arc = Math.sin(activeAnim.t * Math.PI) * 18;
    const ax = activeAnim.fromX + (activeAnim.toX - activeAnim.fromX) * ease;
    const ay = activeAnim.fromY + (activeAnim.toY - activeAnim.fromY) * ease - arc;
    // Subtle drop shadow while lifted
    svg.appendChild(el('circle', {
      cx: ax, cy: ay + 4, r: R,
      fill: 'rgba(0,0,0,0.12)', 'pointer-events': 'none',
    }));
    drawChecker(ax, ay, activeAnim.isWhite, false, false, null, 0, !activeAnim.isWhite);

    if (activeAnim.hitAnim) {
      const h = activeAnim.hitAnim;
      const hx = h.fromX + (h.toX - h.fromX) * ease;
      const hy = h.fromY + (h.toY - h.fromY) * ease - arc * 0.7;
      drawChecker(hx, hy, h.isWhite !== undefined ? h.isWhite : true, false, false, null, 0, false);
    }
  }
}

// Coordinate helper matching renderBoard() geometry for smooth AI checker slides
function getBoardSlotCoord(b, pt, player) {
  const W = 880, H = 540, border = 3, trayW = 42, barW = 46, R = 21;
  const halfW = (W - border * 2 - trayW - barW) / 2;
  const ptW = halfW / 6;
  const topY = border, botY = H - border;
  const trayX = border, leftX = trayX + trayW, barX = leftX + halfW, rightX = barX + barW;
  const barCx = barX + barW / 2;

  if (player === -1 && pt === 0) {
    const idx = Math.min(Math.max(0, b.blackBar - 1), 3);
    return { x: barCx, y: 335 + idx * 36 };
  }
  if (player === 1 && pt === 25) {
    const idx = Math.min(Math.max(0, b.whiteBar - 1), 3);
    return { x: barCx, y: 205 - idx * 36 };
  }
  if (player === -1 && pt === 25) {
    return { x: trayX + trayW / 2, y: topY + 10 + Math.min(b.blackOff, 14) * 12 };
  }
  if (player === 1 && pt === 0) {
    return { x: trayX + trayW / 2, y: botY - 8 - Math.min(b.whiteOff, 14) * 12 };
  }

  let x, isTop;
  if (pt >= 19 && pt <= 24) { x = leftX + (24 - pt + 0.5) * ptW; isTop = true; }
  else if (pt >= 13 && pt <= 18) { x = rightX + (18 - pt + 0.5) * ptW; isTop = true; }
  else if (pt >= 7 && pt <= 12) { x = rightX + (pt - 7 + 0.5) * ptW; isTop = false; }
  else { x = leftX + (pt - 1 + 0.5) * ptW; isTop = false; }

  const count = Math.max(1, Math.abs(b.points[pt] || 0));
  const maxDraw = Math.min(count, 5);
  const stepY = count > 5 ? 36 : 42;
  const i = maxDraw - 1;
  const y = isTop ? topY + R + 3 + i * stepY : botY - R - 3 - i * stepY;
  return { x, y };
}

function waitMs(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function animateSingleStep(animObj, durationMs, token) {
  return new Promise((resolve) => {
    const t0 = performance.now();
    function frame(now) {
      if (token !== animToken) {
        activeAnim = null;
        resolve(false);
        return;
      }
      const t = Math.min(1, (now - t0) / Math.max(16, durationMs));
      activeAnim = { ...animObj, t };
      renderBoard();
      if (t < 1) requestAnimationFrame(frame);
      else {
        activeAnim = null;
        resolve(true);
      }
    }
    requestAnimationFrame(frame);
  });
}

async function animateAiTurn(msg) {
  const token = ++animToken;
  const sp = SPEED_PRESETS[animSpeed] || SPEED_PRESETS.normal;
  const steps = msg.chosenSteps || [];
  const animBoard = cloneBoard(board);

  phase = 'aiAnim';
  aiDiceUsed = 0;
  lastAiDestPts = new Set();
  previewBoard = animBoard;
  els.coachShortText.textContent = `ai rolled ${msg.d1}-${msg.d2}…`;
  updateHUD();

  // Pause briefly so the player can read the AI's dice before pieces move
  await waitMs(sp.diceBeat);
  if (token !== animToken) return;

  for (let i = 0; i < steps.length; i++) {
    const s = steps[i];
    const fromCoord = getBoardSlotCoord(animBoard, s.from, -1);

    // Lift moving black checker from its source
    if (s.from === 0) animBoard.blackBar = Math.max(0, animBoard.blackBar - 1);
    else animBoard.points[s.from]++; // black is negative

    // Prepare optional hit-white-checker slide to bar
    let hitAnim = null;
    if (s.hit && s.to >= 1 && s.to <= 24 && animBoard.points[s.to] === 1) {
      const hitFrom = getBoardSlotCoord(animBoard, s.to, 1);
      animBoard.points[s.to] = 0;
      const tempBarBoard = cloneBoard(animBoard);
      tempBarBoard.whiteBar++;
      const hitTo = getBoardSlotCoord(tempBarBoard, 25, 1);
      hitAnim = { fromX: hitFrom.x, fromY: hitFrom.y, toX: hitTo.x, toY: hitTo.y };
    }

    // Compute destination coordinate after landing
    const destBoard = cloneBoard(animBoard);
    if (s.to === 25) destBoard.blackOff++;
    else destBoard.points[s.to]--;
    const toCoord = getBoardSlotCoord(destBoard, s.to, -1);

    previewBoard = animBoard;
    const ok = await animateSingleStep({
      fromX: fromCoord.x,
      fromY: fromCoord.y,
      toX: toCoord.x,
      toY: toCoord.y,
      isWhite: false,
      hitAnim,
    }, sp.stepMs, token);
    if (!ok || token !== animToken) return;

    // Commit this step onto animBoard
    if (s.to === 25) animBoard.blackOff++;
    else animBoard.points[s.to]--;
    if (hitAnim) animBoard.whiteBar++;
    if (s.to >= 1 && s.to <= 24) lastAiDestPts.add(s.to);
    aiDiceUsed = i + 1;
    previewBoard = animBoard;
    renderBoard();

    if (i < steps.length - 1) {
      await waitMs(sp.gapMs);
      if (token !== animToken) return;
    }
  }

  // Finalize AI turn cleanly
  logMove('B', msg.d1, msg.d2, steps, msg.danced ? null : { eq: msg.stats.equity }, {
    snapBoard: cloneBoard(board),
    playedSteps: steps,
    bestSteps: [],
    player: -1,
    detailHtml: `<strong>B (${msg.d1}-${msg.d2}):</strong> ${fmtSeq(steps, -1)}.`,
  });
  gamePlyCount++;
  board = msg.board;
  previewBoard = cloneBoard(board);
  aiDiceUsed = 0;

  if (board.result !== 0) {
    const mag = Math.abs(board.result);
    finishGame(board.result > 0 ? 1 : -1, mag, mag === 3 ? 'bg' : mag === 2 ? 'gammon' : 'win');
    return;
  }

  saveBgGame();

  const aiMoveTxt = `ai ${msg.d1}-${msg.d2}: ${fmtSeq(steps, -1)}`;
  const whiteEqEst = -msg.stats.equity;
  const shouldPauseForCube = whiteCanDouble && whiteEqEst >= 0.15;

  if (autoRoll && !shouldPauseForCube) {
    els.coachShortText.textContent = aiMoveTxt;
    phase = 'waitRoll';
    pausedForCube = false;
    autoRollPending = true;
    updateHUD();
    await waitMs(sp.postPause);
    if (token !== animToken) return;
    if (phase === 'waitRoll' && board.turn === 1 && autoRollPending) {
      startTurnRoll();
    }
  } else {
    pausedForCube = shouldPauseForCube;
    autoRollPending = false;
    els.coachShortText.textContent = shouldPauseForCube
      ? `${aiMoveTxt} · ahead (roll or double)`
      : `${aiMoveTxt} · tap roll`;
    phase = 'waitRoll';
    updateHUD();
  }
}

async function animateHumanSteps(beforeBoard, steps) {
  const token = ++animToken;
  const dur = animSpeed === 'slow' ? 260 : animSpeed === 'fast' ? 120 : 190;
  const animBoard = cloneBoard(beforeBoard);

  for (let i = 0; i < steps.length; i++) {
    const s = steps[i];
    const fromCoord = getBoardSlotCoord(animBoard, s.from, 1);

    // Lift moving white checker from source
    if (s.from === 25) animBoard.whiteBar = Math.max(0, animBoard.whiteBar - 1);
    else animBoard.points[s.from]--;

    // Prepare optional hit-black-checker slide to black bar
    let hitAnim = null;
    if (s.to >= 1 && s.to <= 24 && animBoard.points[s.to] === -1) {
      const hitFrom = getBoardSlotCoord(animBoard, s.to, -1);
      animBoard.points[s.to] = 0;
      const tempBarBoard = cloneBoard(animBoard);
      tempBarBoard.blackBar++;
      const hitTo = getBoardSlotCoord(tempBarBoard, 0, -1);
      hitAnim = { fromX: hitFrom.x, fromY: hitFrom.y, toX: hitTo.x, toY: hitTo.y, isWhite: false };
    }

    const destBoard = cloneBoard(animBoard);
    if (s.to === 0) destBoard.whiteOff++;
    else destBoard.points[s.to]++;
    const toCoord = getBoardSlotCoord(destBoard, s.to, 1);

    previewBoard = animBoard;
    const ok = await animateSingleStep({
      fromX: fromCoord.x,
      fromY: fromCoord.y,
      toX: toCoord.x,
      toY: toCoord.y,
      isWhite: true,
      hitAnim,
    }, dur, token);
    if (!ok || token !== animToken) return;

    if (s.to === 0) animBoard.whiteOff++;
    else animBoard.points[s.to]++;
    if (hitAnim) animBoard.blackBar++;
    previewBoard = animBoard;
    renderBoard();
  }

  if (token === animToken) {
    previewBoard = computePreviewBoard();
    updateHUD();
  }
}

function applyHumanOption(steps) {
  const beforeBoard = computePreviewBoard();
  chosenSteps.push(...steps);
  selectedFrom = null;
  const nextInfo = getValidNextSteps();
  if (nextInfo.map.has(25)) selectedFrom = 25;
  animateHumanSteps(beforeBoard, steps);
}

function onPointClick(pt) {
  if (phase !== 'humanMove') return;
  const { map } = getValidNextSteps();

  // If clicking a valid destination for currently selected source, apply all steps in that option (1..4)!
  if (selectedFrom !== null && map.has(selectedFrom)) {
    const match = map.get(selectedFrom).find((s) => s.to === pt);
    if (match) {
      applyHumanOption(match.steps);
      return;
    }
  }

  if (map.has(pt)) {
    const dests = map.get(pt);
    // Tap-to-move directly if there is only ONE legal option from this column!
    if (dests.length === 1) {
      applyHumanOption(dests[0].steps);
      return;
    }
    selectedFrom = selectedFrom === pt ? null : pt;
    updateHUD();
  }
}

function rollRandomDice(allowDoubles = true) {
  const d1 = 1 + Math.floor(Math.random() * 6);
  let d2 = 1 + Math.floor(Math.random() * 6);
  if (!allowDoubles) {
    while (d2 === d1) d2 = 1 + Math.floor(Math.random() * 6);
  }
  return [d1, d2];
}

function startTurnRoll() {
  if (!board || board.result !== 0) return;
  autoRollPending = false;
  pausedForCube = false;
  dice = rollRandomDice(gamePlyCount > 0);
  diceOwner = board.turn;
  chosenSteps = [];
  selectedFrom = null;
  previewBoard = cloneBoard(board);
  coachData = null;

  if (board.turn === 1) {
    phase = 'humanMove';
    worker.postMessage({
      type: 'genMoves',
      id: ++reqId,
      board,
      d1: dice[0],
      d2: dice[1],
      withCoach: coachEnabled,
    });
  } else {
    if (blackCanDouble) {
      phase = 'aiThink';
      updateHUD();
      worker.postMessage({ type: 'evalCube', id: ++reqId, board, player: -1 });
    } else {
      executeAiRoll();
    }
  }
}

function executeAiRoll() {
  phase = 'aiThink';
  updateHUD();
  worker.postMessage({
    type: 'aiMove',
    id: ++reqId,
    board,
    d1: dice[0],
    d2: dice[1],
    level: aiLevel,
  });
}

function offerHumanDouble() {
  if (phase !== 'waitRoll' || !whiteCanDouble) return;
  worker.postMessage({ type: 'evalCube', id: ++reqId, board, player: 1 });
}

function confirmHumanMove() {
  const { completedMoveIndex } = getValidNextSteps();
  if (completedMoveIndex < 0) return;
  animToken++;
  activeAnim = null;
  previewBoard = computePreviewBoard();
  const ann = gradeHumanPlay(completedMoveIndex);
  const playedSteps = legalMoves[completedMoveIndex].steps;
  const bestSteps = (coachData && completedMoveIndex !== coachData.bestIndex && ann && ann.loss >= 0.045)
    ? legalMoves[coachData.bestIndex].steps
    : [];
  const detailHtml = (bestSteps.length > 0)
    ? `<strong>W (${dice[0]}-${dice[1]}):</strong> played ${fmtSeq(playedSteps, 1)} (red dashed) · best <strong>${ann.bestStr}</strong> (green) — <em>${ann.why || 'higher equity'}.</em>`
    : `<strong>W (${dice[0]}-${dice[1]}):</strong> ${fmtSeq(playedSteps, 1)} (eq ${ann ? (ann.eq >= 0 ? '+' : '') + ann.eq.toFixed(3) : '—'}).`;
  logMove('W', dice[0], dice[1], playedSteps, ann, {
    snapBoard: cloneBoard(board),
    playedSteps,
    bestSteps,
    player: 1,
    detailHtml,
  });
  gamePlyCount++;
  worker.postMessage({
    type: 'applyMove',
    id: ++reqId,
    board,
    d1: dice[0],
    d2: dice[1],
    moveIndex: completedMoveIndex,
  });
}

function finishGame(winner, basePts, reason) {
  const pts = basePts * cubeValue;
  if (winner === 1) whiteScore += pts;
  else blackScore += pts;

  recordCompletedGame(tutorStore, {
    pr: currentGamePR(),
    decisions: gameDecisions,
    blunders: gameBlunders,
    result: winner * pts,
    matchTarget,
  });

  worker.postMessage({ type: 'recordWin', id: ++reqId, winner, points: pts });

  phase = 'gameOver';
  localStorage.removeItem(BG_SAVE_KEY);
  els.coachGradeDot.className = `grade-dot ${winner === 1 ? 'great' : 'blund'}`;
  els.coachShortText.textContent = `${winner === 1 ? 'you' : 'ai'} +${pts} (${reason}) · ${whiteScore}–${blackScore}`;
  updateHUD();
}

const BG_SAVE_KEY = 'bg_active_game_v1';

function saveBgGame() {
  try {
    if (!board || board.result !== 0 || matchWinner !== 0) {
      localStorage.removeItem(BG_SAVE_KEY);
      return;
    }
    localStorage.setItem(BG_SAVE_KEY, JSON.stringify({
      board,
      matchTarget,
      whiteScore,
      blackScore,
      cubeValue,
      cubeOwner,
      isCrawford,
      gamePlyCount,
      gameEqLoss,
      gameDecisions,
      gameBlunders,
      totalEqLoss,
      gradedDecisions,
      blunderCount,
      aiLevel,
      autoRoll,
      coachEnabled,
    }));
  } catch {}
}

function tryRestoreBgGame() {
  try {
    const raw = localStorage.getItem(BG_SAVE_KEY);
    if (!raw) return false;
    const s = JSON.parse(raw);
    if (!s || !s.board || !Array.isArray(s.board.points) || s.board.result !== 0) return false;
    matchTarget = typeof s.matchTarget === 'number' ? s.matchTarget : 5;
    whiteScore = s.whiteScore || 0;
    blackScore = s.blackScore || 0;
    cubeValue = s.cubeValue || 1;
    cubeOwner = s.cubeOwner || 0;
    isCrawford = Boolean(s.isCrawford);
    gamePlyCount = s.gamePlyCount || 0;
    gameEqLoss = s.gameEqLoss || 0;
    gameDecisions = s.gameDecisions || 0;
    gameBlunders = s.gameBlunders || 0;
    totalEqLoss = s.totalEqLoss || 0;
    gradedDecisions = s.gradedDecisions || 0;
    blunderCount = s.blunderCount || 0;
    if (s.aiLevel) {
      aiLevel = s.aiLevel;
      els.levelSeg.querySelectorAll('.seg').forEach((b) => b.classList.toggle('active', Number(b.dataset.val) === aiLevel));
    }
    els.matchSeg.querySelectorAll('.seg').forEach((b) => b.classList.toggle('active', Number(b.dataset.val) === matchTarget));
    if (typeof s.autoRoll === 'boolean') {
      autoRoll = s.autoRoll;
      els.autoRollToggle.classList.toggle('on', autoRoll);
      els.autoRollToggle.textContent = autoRoll ? 'on' : 'off';
    }
    if (typeof s.coachEnabled === 'boolean') {
      coachEnabled = s.coachEnabled;
      els.coachToggle.classList.toggle('on', coachEnabled);
      els.coachToggle.textContent = coachEnabled ? 'on' : 'off';
      els.coachStrip.classList.toggle('hidden', !coachEnabled);
    }
    updatePrUI();
    els.coachShortText.textContent = 'resumed saved game';
    worker.postMessage({
      type: 'restore',
      id: ++reqId,
      board: s.board,
      matchTarget,
      whiteScore,
      blackScore,
      cubeValue,
      cubeOwner,
    });
    return true;
  } catch {
    return false;
  }
}

function startNewMatch() {
  localStorage.removeItem(BG_SAVE_KEY);
  animToken++;
  activeAnim = null;
  aiDiceUsed = 0;
  whiteScore = 0;
  blackScore = 0;
  cubeValue = 1;
  cubeOwner = 0;
  isCrawford = false;
  matchWinner = 0;
  gameEqLoss = 0;
  gameDecisions = 0;
  gameBlunders = 0;
  totalEqLoss = 0;
  gradedDecisions = 0;
  blunderCount = 0;
  gamePlyCount = 0;
  lastAiDestPts = new Set();
  dice = null;
  els.moveLog.innerHTML = '';
  els.coachGradeDot.className = 'grade-dot';
  els.coachShortText.textContent = 'tap roll to begin';
  els.coachDetailBox.textContent = 'make a move to see equity analysis.';
  updatePrUI();
  worker.postMessage({ type: 'init', id: ++reqId, matchTarget });
}

worker.onmessage = (e) => {
  const msg = e.data;
  if (msg.type === 'error') {
    console.error('Worker error:', msg.error);
    return;
  }

  if (msg.type === 'matchUpdate') {
    cubeValue = msg.match.cubeValue;
    isCrawford = msg.match.isCrawford;
    whiteCanDouble = msg.match.whiteCanDouble;
    blackCanDouble = msg.match.blackCanDouble;
    updateHUD();
    return;
  }

  if (msg.type === 'winRecorded') {
    matchWinner = msg.matchWinner;
    if (matchWinner !== 0) {
      const pr = currentPR();
      els.coachShortText.textContent =
        `${matchWinner === 1 ? 'You win' : 'AI wins'} match ${whiteScore}–${blackScore}` +
        (pr !== null ? ` · Final PR ${pr.toFixed(1)}` : '');
    }
    updateHUD();
    return;
  }

  if (msg.type === 'cubeEval') {
    if (msg.player === 1) {
      // Human offered double
      if (msg.oppTakes) {
        cubeOwner = -1;
        worker.postMessage({ type: 'acceptDouble', id: ++reqId, doubler: 1 });
        els.coachShortText.textContent = `AI Takes (Cube ${cubeValue * 2}) · Tap Roll`;
      } else {
        finishGame(1, 1, 'AI dropped');
      }
    } else {
      // AI evaluating double before rolling
      if (msg.shouldDouble) {
        pendingAiCube = msg;
        phase = 'cubeOffer';
        els.cubeModalTitle.textContent = `AI Doubles to ${cubeValue * 2}`;
        els.cubeModalDetail.textContent =
          (matchTarget > 0 ? `Match to ${matchTarget} · ` : '') +
          `You ${whiteScore} – ${blackScore} AI  |  Pips ${board.whitePips} vs ${board.blackPips}`;
        els.cubeModal.classList.remove('hidden');
        updateHUD();
      } else {
        executeAiRoll();
      }
    }
    return;
  }

  if (msg.type === 'board') {
    board = msg.board;
    previewBoard = cloneBoard(board);
    chosenSteps = [];
    selectedFrom = null;
    legalMoves = [];
    if (msg.match) {
      cubeValue = msg.match.cubeValue;
      cubeOwner = msg.restored ? (msg.match.cubeOwner || 0) : 0;
      isCrawford = msg.match.isCrawford;
      whiteCanDouble = msg.match.whiteCanDouble;
      blackCanDouble = msg.match.blackCanDouble;
    }

    if (board.result !== 0) {
      const mag = Math.abs(board.result);
      finishGame(board.result > 0 ? 1 : -1, mag, mag === 3 ? 'BG' : mag === 2 ? 'Gammon' : 'Win');
      return;
    }

    saveBgGame();

    if (board.turn === -1) {
      setTimeout(startTurnRoll, 260);
    } else {
      phase = 'waitRoll';
      pausedForCube = false;
      autoRollPending = autoRoll;
      updateHUD();
      if (autoRoll) setTimeout(startTurnRoll, 220);
    }
    return;
  }

  if (msg.type === 'legalMoves') {
    legalMoves = msg.legal;
    coachData = msg.coach;
    if (legalMoves.length === 0) {
      logMove('W', dice[0], dice[1], []);
      els.coachShortText.textContent = `rolled ${dice[0]}-${dice[1]} — danced`;
      updateHUD();
      setTimeout(() => {
        worker.postMessage({ type: 'applyMove', id: ++reqId, board, d1: dice[0], d2: dice[1], moveIndex: -1 });
      }, 700);
      return;
    }
    if (board.whiteBar > 0) selectedFrom = 25;
    if (els.coachShortText.textContent === 'tap roll to begin' || gamePlyCount === 0) {
      els.coachShortText.textContent = `rolled ${dice[0]}-${dice[1]} · select a checker`;
    }
    updateHUD();
    return;
  }

  if (msg.type === 'aiResult') {
    animateAiTurn(msg);
  }
};

function renderInsightsTab() {
  const sum = buildTutorSummary(tutorStore);
  els.avgPrLabel.textContent = sum.avgPr !== null
    ? `weighted pr ${sum.avgPr.toFixed(1)}`
    : 'weighted pr —';
  els.gamesPlayedLabel.textContent = `${sum.gamesCount} game${sum.gamesCount === 1 ? '' : 's'} · ${sum.totalDecisions} dec`;
  renderPrSparkline(els.prSparkline, tutorStore.games, sum.ema);

  if (els.overallTrendNote) {
    els.overallTrendNote.textContent = sum.gamesCount >= 6
      ? `trend: ${sum.overallTrend.phrase}.`
      : 'bold line = decision-weighted rolling average · dots = individual games.';
  }

  if (sum.weaknesses.length === 0 && sum.strengths.length === 0) {
    els.tutorNotes.textContent = 'play a few more turns to detect recurring error patterns and trend curves.';
  } else {
    const bullets = [];
    sum.weaknesses.forEach((w) => {
      const subTxt = w.topSubs.length > 0 ? ` — mostly ${w.topSubs[0].label} (${w.topSubs[0].count}×)` : '';
      const trendTxt = w.trend.code !== 'warming' ? ` · <em>${w.trend.badge}</em>` : '';
      bullets.push(`<li><strong>${w.label}</strong> (pr ${w.pr.toFixed(1)})${subTxt}${trendTxt}. ${w.drill}</li>`);
    });
    sum.strengths.forEach((s) => {
      const trendTxt = s.trend.code !== 'warming' ? ` · ${s.trend.badge}` : '';
      bullets.push(`<li>strong area: <strong>${s.label}</strong> (pr ${s.pr.toFixed(1)}${trendTxt})</li>`);
    });
    els.tutorNotes.innerHTML = `<ul>${bullets.join('')}</ul>`;
  }

  els.categoryBars.innerHTML = '';
  sum.entries.forEach((e) => {
    const pct = Math.min(100, (e.pr / 25) * 100);
    const card = document.createElement('div');
    card.className = 'cat-item';

    const failText = e.topSubs.length > 0
      ? e.topSubs.map((s) => `${s.label} (${s.count}×)`).join(', ')
      : (e.pr < 7.5 ? 'no major recurring leak here yet' : e.headline);

    const exHtml = e.lastExample
      ? `<div class="cat-example">last leak (${e.lastExample.dice}): played <strong>${e.lastExample.played}</strong> → best <strong>${e.lastExample.best}</strong> (−${e.lastExample.loss.toFixed(2)})</div>`
      : '';

    card.innerHTML = `
      <div class="cat-item-top">
        <span class="cat-item-title">${e.label}</span>
        <span class="cat-item-meta">
          ${renderMiniCategoryCurve(e.prSeries)}
          <span>pr ${e.pr.toFixed(1)} (${e.count})</span>
          <span class="cat-chev">›</span>
        </span>
      </div>
      <div class="cat-bar-bg"><div class="cat-bar-fill" style="width:${pct.toFixed(0)}%"></div></div>
      <div class="cat-trend ${e.trend.tone}"><strong>${e.trend.badge}</strong></div>
      <div class="cat-details">
        <div class="cat-trend ${e.trend.tone}">${e.trend.phrase}</div>
        <div class="cat-coach-line"><span class="k">usual fail:</span> ${failText}</div>
        <div class="cat-coach-line"><span class="k">how to improve:</span> ${e.drill}</div>
        ${exHtml}
        ${getBgConceptDiagram(e.key)}
      </div>
    `;
    card.addEventListener('click', () => {
      const wasOpen = card.classList.contains('open');
      els.categoryBars.querySelectorAll('.cat-item.open').forEach((c) => c.classList.remove('open'));
      if (!wasOpen) card.classList.add('open');
    });
    els.categoryBars.appendChild(card);
  });
}

function openMenu(tab = 'options') {
  els.menuOverlay.classList.remove('hidden');
  switchTab(tab);
}

function closeMenu() {
  els.menuOverlay.classList.add('hidden');
}

function switchTab(tab) {
  document.querySelectorAll('.tab-btn').forEach((b) => {
    b.classList.toggle('active', b.dataset.tab === tab);
  });
  ['options', 'insights', 'moves'].forEach((t) => {
    document.getElementById(`tab-${t}`).classList.toggle('hidden', t !== tab);
  });
  if (tab === 'insights') renderInsightsTab();
  if (tab === 'moves' && board) {
    renderBgReviewBoard({ snapBoard: board, playedSteps: [], bestSteps: [], player: 1 });
  }
}

// UI Events
els.primaryBtn.addEventListener('click', () => {
  if (phase === 'waitRoll') startTurnRoll();
  else if (phase === 'humanMove') confirmHumanMove();
  else if (phase === 'gameOver') {
    if (matchWinner !== 0) startNewMatch();
    else {
      dice = null;
      gamePlyCount = 0;
      gameEqLoss = 0;
      gameDecisions = 0;
      gameBlunders = 0;
      updatePrUI();
      worker.postMessage({ type: 'nextGame', id: ++reqId });
    }
  }
});

els.doubleBtn.addEventListener('click', offerHumanDouble);

els.undoBtn.addEventListener('click', () => {
  if (phase !== 'humanMove' || chosenSteps.length === 0) return;
  animToken++;
  activeAnim = null;
  chosenSteps.pop();
  previewBoard = computePreviewBoard();
  selectedFrom = previewBoard.whiteBar > 0 ? 25 : null;
  updateHUD();
});

els.takeCubeBtn.addEventListener('click', () => {
  els.cubeModal.classList.add('hidden');
  cubeOwner = 1;
  worker.postMessage({ type: 'acceptDouble', id: ++reqId, doubler: -1 });
  if (pendingAiCube) {
    recordDecision(tutorStore, 'cube', pendingAiCube.oppTakes ? 0.0 : 0.12);
    if (coachEnabled) {
      els.coachGradeDot.className = `grade-dot ${pendingAiCube.oppTakes ? 'great' : 'blund'}`;
      els.coachShortText.textContent = pendingAiCube.oppTakes ? 'good take' : 'cube error: should drop';
    }
  }
  executeAiRoll();
});

els.dropCubeBtn.addEventListener('click', () => {
  els.cubeModal.classList.add('hidden');
  if (pendingAiCube) {
    recordDecision(tutorStore, 'cube', pendingAiCube.oppTakes ? 0.12 : 0.0);
  }
  const note = pendingAiCube && pendingAiCube.oppTakes ? 'dropped (takeable)' : 'good drop';
  finishGame(-1, 1, note);
});

els.menuBtn.addEventListener('click', () => openMenu('options'));
els.insightsBtn.addEventListener('click', () => openMenu('insights'));
els.movesBtn.addEventListener('click', () => openMenu('moves'));
els.coachPillBtn.addEventListener('click', () => openMenu('insights'));
els.closeMenuBtn.addEventListener('click', closeMenu);
document.querySelectorAll('.tab-btn').forEach((b) => {
  b.addEventListener('click', () => switchTab(b.dataset.tab));
});

// Segmented controls & custom pill switches
els.levelSeg.querySelectorAll('.seg').forEach((btn) => {
  btn.addEventListener('click', () => {
    aiLevel = Number(btn.dataset.val);
    els.levelSeg.querySelectorAll('.seg').forEach((b) => b.classList.toggle('active', b === btn));
  });
});

els.matchSeg.querySelectorAll('.seg').forEach((btn) => {
  btn.addEventListener('click', () => {
    matchTarget = Number(btn.dataset.val);
    els.matchSeg.querySelectorAll('.seg').forEach((b) => b.classList.toggle('active', b === btn));
    closeMenu();
    startNewMatch();
  });
});

els.autoRollToggle.addEventListener('click', () => {
  autoRoll = !autoRoll;
  els.autoRollToggle.classList.toggle('on', autoRoll);
  els.autoRollToggle.textContent = autoRoll ? 'on' : 'off';
  els.autoRollToggle.setAttribute('aria-pressed', String(autoRoll));
});

els.coachToggle.addEventListener('click', () => {
  coachEnabled = !coachEnabled;
  els.coachToggle.classList.toggle('on', coachEnabled);
  els.coachToggle.textContent = coachEnabled ? 'on' : 'off';
  els.coachToggle.setAttribute('aria-pressed', String(coachEnabled));
  els.coachStrip.classList.toggle('hidden', !coachEnabled);
});

els.hintBtn.addEventListener('click', () => {
  if (phase !== 'humanMove' || !coachData) return;
  const lines = coachData.topMoves.slice(0, 3).map((tm, i) =>
    `#${i + 1} <strong>${fmtSeq(legalMoves[tm.moveIndex]?.steps, 1)}</strong> (${tm.equity >= 0 ? '+' : ''}${tm.equity.toFixed(3)})`
  );
  els.coachDetailBox.innerHTML = lines.join('<br/>');
  switchTab('moves');
});

// Initialize speed segmented control from localStorage
if (els.speedSeg) {
  els.speedSeg.querySelectorAll('.seg').forEach((btn) => {
    btn.classList.toggle('active', btn.dataset.val === animSpeed);
    btn.addEventListener('click', () => {
      animSpeed = btn.dataset.val;
      localStorage.setItem('bg_anim_speed', animSpeed);
      els.speedSeg.querySelectorAll('.seg').forEach((b) => b.classList.toggle('active', b === btn));
    });
  });
}

if (els.resignBtn) {
  els.resignBtn.addEventListener('click', () => {
    if (!board || phase === 'gameOver') return;
    animToken++;
    activeAnim = null;
    // Compute proper backgammon resignation stake (1=single, 2=gammon, 3=backgammon)
    let stake = 1;
    if (board.whiteOff === 0) {
      let inOppHome = board.whiteBar > 0;
      for (let pt = 19; pt <= 24; pt++) {
        if (board.points[pt] > 0) inOppHome = true;
      }
      stake = inOppHome ? 3 : 2;
    }
    let label = stake === 3 ? 'resigned (bg)' : stake === 2 ? 'resigned (gammon)' : 'resigned';
    // Flag premature resignation if coach saw a still-playable position (eq > -0.60)
    if (coachData && typeof coachData.bestEquity === 'number' && coachData.bestEquity > -0.60) {
      const resignLoss = Math.min(0.40, Math.max(0.08, (coachData.bestEquity + 1.0) * 0.25));
      gameEqLoss += resignLoss;
      gameDecisions++;
      gameBlunders++;
      totalEqLoss += resignLoss;
      gradedDecisions++;
      blunderCount++;
      updatePrUI();
      recordDecision(tutorStore, 'cube', resignLoss);
      label = `resigned playable (${coachData.bestEquity >= 0 ? '+' : ''}${coachData.bestEquity.toFixed(2)})`;
    }
    closeMenu();
    finishGame(-1, stake, label);
  });
}

if (els.exportBgBtn) {
  els.exportBgBtn.addEventListener('click', async () => {
    const rows = Array.from(els.moveLog.querySelectorAll('.log-row'))
      .reverse()
      .map((r, i) => `${i + 1}. ${r.textContent.replace(/\s+/g, ' ').trim()}`);
    const gpr = currentGamePR();
    const header = `Backgammon (${matchTarget > 0 ? `${matchTarget}pt` : 'Money'}, ${whiteScore}-${blackScore}${gpr !== null ? `, PR ${gpr.toFixed(1)}` : ''})`;
    const txt = [header, ...rows].join('\n');
    try {
      await navigator.clipboard.writeText(txt);
      els.exportBgBtn.textContent = 'copied!';
      setTimeout(() => { els.exportBgBtn.textContent = 'copy log'; }, 1500);
    } catch {
      const blob = new Blob([txt], { type: 'text/plain' });
      const a = document.createElement('a');
      a.href = URL.createObjectURL(blob);
      a.download = 'backgammon-game.txt';
      a.click();
    }
  });
}

els.newMatchBtn.addEventListener('click', () => { closeMenu(); startNewMatch(); });
els.resetHistoryBtn.addEventListener('click', () => {
  tutorStore = resetTutorStore();
  renderInsightsTab();
});

// Boot: restore any in-progress game from localStorage, else start fresh
if (!tryRestoreBgGame()) startNewMatch();
