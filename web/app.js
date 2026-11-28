import {
  loadTutorStore,
  resetTutorStore,
  classifyMovePattern,
  explainMoveDifference,
  recordDecision,
  recordCompletedGame,
  buildTutorSummary,
  renderPrSparkline,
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
  autoRollToggle: document.getElementById('autoRollToggle'),
  coachToggle: document.getElementById('coachToggle'),
  hintBtn: document.getElementById('hintBtn'),
  newMatchBtn: document.getElementById('newMatchBtn'),
  resetHistoryBtn: document.getElementById('resetHistoryBtn'),
  prSparkline: document.getElementById('prSparkline'),
  avgPrLabel: document.getElementById('avgPrLabel'),
  gamesPlayedLabel: document.getElementById('gamesPlayedLabel'),
  tutorNotes: document.getElementById('tutorNotes'),
  categoryBars: document.getElementById('categoryBars'),
  drawerPr: document.getElementById('drawerPr'),
  coachDetailBox: document.getElementById('coachDetailBox'),
  moveLog: document.getElementById('moveLog'),
};

const worker = new Worker('./worker.js', { type: 'module' });

let reqId = 0;
let board = null;
let previewBoard = null;
let dice = null;
let legalMoves = [];
let coachData = null;
let chosenSteps = [];
let selectedFrom = null;
let phase = 'waitRoll'; // 'waitRoll' | 'humanMove' | 'aiThink' | 'cubeOffer' | 'gameOver'
let gamePlyCount = 0;
let lastAiDestPts = new Set(); // points where AI just landed checkers
let autoRollPending = false;
let pausedForCube = false;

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

function currentPR() {
  return gradedDecisions > 0 ? (totalEqLoss / gradedDecisions) * 500 : null;
}

function updatePrUI() {
  const pr = currentPR();
  els.prTag.textContent = pr === null ? 'PR —' : `PR ${pr.toFixed(1)}`;
  els.drawerPr.textContent = pr === null ? 'PR —' : `PR ${pr.toFixed(1)} (${gradedDecisions})`;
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

function logMove(who, d1, d2, steps, annotation = null) {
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
  els.moveLog.prepend(row);
}

function gradeHumanPlay(moveIndex) {
  if (!coachData) return null;
  const bestEq = coachData.bestEquity;
  const playedEq = coachData.moveEquities[moveIndex] ?? bestEq;
  const loss = Math.max(0, bestEq - playedEq);
  if (legalMoves.length > 1) {
    totalEqLoss += loss;
    gradedDecisions++;
    if (loss >= 0.14) blunderCount++;
    updatePrUI();

    // Classify pattern & persist into over-time Tutor store
    const cat = classifyMovePattern({
      board,
      plyCount: gamePlyCount,
      playedSteps: legalMoves[moveIndex]?.steps,
      bestSteps: legalMoves[coachData.bestIndex]?.steps,
    });
    recordDecision(tutorStore, cat, loss);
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

  const bestStr = fmtSeq(legalMoves[coachData.bestIndex]?.steps, 1);
  const eqStr = `${playedEq >= 0 ? '+' : ''}${playedEq.toFixed(2)}`;
  const why = (moveIndex !== coachData.bestIndex && loss >= 0.045)
    ? explainMoveDifference({
        board,
        plyCount: gamePlyCount,
        playedSteps: legalMoves[moveIndex]?.steps,
        bestSteps: legalMoves[coachData.bestIndex]?.steps,
      })
    : '';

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

  if (phase === 'waitRoll') {
    els.primaryBtn.textContent = 'roll';
    els.primaryBtn.disabled = board.turn !== 1;
  } else if (phase === 'humanMove') {
    const { completedMoveIndex } = getValidNextSteps();
    els.primaryBtn.textContent = 'done';
    els.primaryBtn.disabled = completedMoveIndex < 0;
  } else if (phase === 'aiThink') {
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
    const isWhiteDice = board.turn === 1;
    const baseX = isWhiteDice ? rightX + halfW / 2 : leftX + halfW / 2;
    const spacing = 44;
    const startX = baseX - ((all.length - 1) * spacing) / 2;

    const diceGroup = el('g', { class: canTapConfirm ? 'clickable' : '' });
    if (canTapConfirm) diceGroup.addEventListener('click', confirmHumanMove);

    all.forEach((val, idx) => {
      const rIdx = remCopy.indexOf(val);
      let used = false;
      if (rIdx !== -1) remCopy.splice(rIdx, 1);
      else used = true;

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
}

function onPointClick(pt) {
  if (phase !== 'humanMove') return;
  const { map } = getValidNextSteps();

  // If clicking a valid destination for currently selected source, apply all steps in that option (1..4)!
  if (selectedFrom !== null && map.has(selectedFrom)) {
    const match = map.get(selectedFrom).find((s) => s.to === pt);
    if (match) {
      chosenSteps.push(...match.steps);
      previewBoard = computePreviewBoard();
      selectedFrom = null;
      const nextInfo = getValidNextSteps();
      if (nextInfo.map.has(25)) selectedFrom = 25;
      updateHUD();
      return;
    }
  }

  if (map.has(pt)) {
    const dests = map.get(pt);
    // Tap-to-move directly if there is only ONE legal option from this column!
    if (dests.length === 1) {
      chosenSteps.push(...dests[0].steps);
      previewBoard = computePreviewBoard();
      selectedFrom = null;
      const nextInfo = getValidNextSteps();
      if (nextInfo.map.has(25)) selectedFrom = 25;
      updateHUD();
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
  const ann = gradeHumanPlay(completedMoveIndex);
  logMove('W', dice[0], dice[1], legalMoves[completedMoveIndex].steps, ann);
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
    pr: currentPR(),
    decisions: gradedDecisions,
    blunders: blunderCount,
    result: winner * pts,
    matchTarget,
  });

  worker.postMessage({ type: 'recordWin', id: ++reqId, winner, points: pts });

  phase = 'gameOver';
  els.coachGradeDot.className = `grade-dot ${winner === 1 ? 'great' : 'blund'}`;
  els.coachShortText.textContent = `${winner === 1 ? 'you' : 'ai'} +${pts} (${reason}) · ${whiteScore}–${blackScore}`;
  updateHUD();
}

function startNewMatch() {
  whiteScore = 0;
  blackScore = 0;
  cubeValue = 1;
  cubeOwner = 0;
  isCrawford = false;
  matchWinner = 0;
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
      cubeOwner = 0;
      isCrawford = msg.match.isCrawford;
      whiteCanDouble = msg.match.whiteCanDouble;
      blackCanDouble = msg.match.blackCanDouble;
    }

    if (board.result !== 0) {
      const mag = Math.abs(board.result);
      finishGame(board.result > 0 ? 1 : -1, mag, mag === 3 ? 'BG' : mag === 2 ? 'Gammon' : 'Win');
      return;
    }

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
    logMove('B', msg.d1, msg.d2, msg.chosenSteps, msg.danced ? null : { eq: msg.stats.equity });
    gamePlyCount++;
    lastAiDestPts = new Set((msg.chosenSteps || []).map((s) => s.to).filter((pt) => pt >= 1 && pt <= 24));
    board = msg.board;
    previewBoard = cloneBoard(board);
    if (board.result !== 0) {
      const mag = Math.abs(board.result);
      finishGame(board.result > 0 ? 1 : -1, mag, mag === 3 ? 'bg' : mag === 2 ? 'gammon' : 'win');
      return;
    }

    const aiMoveTxt = `ai ${msg.d1}-${msg.d2}: ${fmtSeq(msg.chosenSteps, -1)}`;
    const whiteEqEst = -msg.stats.equity;
    const shouldPauseForCube = whiteCanDouble && whiteEqEst >= 0.15;

    if (autoRoll && !shouldPauseForCube) {
      els.coachShortText.textContent = aiMoveTxt;
      phase = 'waitRoll';
      pausedForCube = false;
      autoRollPending = true;
      updateHUD();
      setTimeout(startTurnRoll, 220);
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
};

function renderInsightsTab() {
  const sum = buildTutorSummary(tutorStore);
  els.avgPrLabel.textContent = sum.avgPr !== null ? `avg pr ${sum.avgPr.toFixed(1)}` : 'avg pr —';
  els.gamesPlayedLabel.textContent = `${sum.gamesCount} game${sum.gamesCount === 1 ? '' : 's'}`;
  renderPrSparkline(els.prSparkline, tutorStore.games);

  if (sum.weaknesses.length === 0 && sum.strengths.length === 0) {
    els.tutorNotes.textContent = 'play a few more turns to detect recurring error patterns.';
  } else {
    const bullets = [];
    sum.weaknesses.forEach((w) => {
      bullets.push(`<li><strong>${w.label}</strong> (pr ${w.pr.toFixed(1)}, ${w.count}×): ${w.advice}</li>`);
    });
    sum.strengths.forEach((s) => {
      bullets.push(`<li>strong area: <strong>${s.label}</strong> (pr ${s.pr.toFixed(1)})</li>`);
    });
    els.tutorNotes.innerHTML = `<ul>${bullets.join('')}</ul>`;
  }

  els.categoryBars.innerHTML = '';
  sum.entries.forEach((e) => {
    const pct = Math.min(100, (e.pr / 25) * 100);
    const card = document.createElement('div');
    card.className = 'cat-item';
    card.innerHTML = `
      <div class="cat-item-top">
        <span>${e.label}</span>
        <span>pr ${e.pr.toFixed(1)} (${e.count})</span>
      </div>
      <div class="cat-bar-bg"><div class="cat-bar-fill" style="width:${pct.toFixed(0)}%"></div></div>
    `;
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
}

// UI Events
els.primaryBtn.addEventListener('click', () => {
  if (phase === 'waitRoll') startTurnRoll();
  else if (phase === 'humanMove') confirmHumanMove();
  else if (phase === 'gameOver') {
    if (matchWinner !== 0) startNewMatch();
    else { dice = null; gamePlyCount = 0; worker.postMessage({ type: 'nextGame', id: ++reqId }); }
  }
});

els.doubleBtn.addEventListener('click', offerHumanDouble);

els.undoBtn.addEventListener('click', () => {
  if (phase !== 'humanMove' || chosenSteps.length === 0) return;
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

els.newMatchBtn.addEventListener('click', () => { closeMenu(); startNewMatch(); });
els.resetHistoryBtn.addEventListener('click', () => {
  tutorStore = resetTutorStore();
  renderInsightsTab();
});

// Boot
startNewMatch();
