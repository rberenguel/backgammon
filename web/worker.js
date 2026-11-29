import createBgEngine from './wasm/bg_engine.mjs';

let mod = null;

async function ensureLoaded() {
  if (!mod) mod = await createBgEngine();
  return mod;
}

function writeBoard(m, b) {
  m._bg_init();
  for (let i = 1; i <= 24; i++) {
    m._bg_set_point(i, b.points[i] || 0);
  }
  m._bg_set_meta(b.whiteBar, b.blackBar, b.whiteOff, b.blackOff, b.turn);
}

function readBoard(m) {
  const points = new Array(26).fill(0);
  for (let i = 1; i <= 24; i++) {
    points[i] = m._bg_get_point(i);
  }
  return {
    points,
    whiteBar: m._bg_get_white_bar(),
    blackBar: m._bg_get_black_bar(),
    whiteOff: m._bg_get_white_off(),
    blackOff: m._bg_get_black_off(),
    turn: m._bg_get_turn(),
    whitePips: m._bg_get_pip_count(1),
    blackPips: m._bg_get_pip_count(-1),
    isPureRace: m._bg_is_pure_race() === 1,
    result: m._bg_game_result(),
  };
}

function readLegalMoves(m, count) {
  const list = [];
  for (let i = 0; i < count; i++) {
    const sc = m._bg_move_step_count(i);
    const steps = [];
    for (let s = 0; s < sc; s++) {
      steps.push({
        from: m._bg_move_step_from(i, s),
        to: m._bg_move_step_to(i, s),
        die: m._bg_move_step_die(i, s),
        hit: m._bg_move_step_hit(i, s) === 1,
      });
    }
    list.push({ index: i, steps });
  }
  return list;
}

self.onmessage = async (e) => {
  const msg = e.data;
  try {
    const m = await ensureLoaded();

    if (msg.type === 'restore') {
      m._bg_match_reset(msg.matchTarget ?? 5);
      if (msg.whiteScore > 0) m._bg_match_record_win(1, msg.whiteScore);
      if (msg.blackScore > 0) m._bg_match_record_win(-1, msg.blackScore);
      m._bg_match_next_game();
      let c = 1;
      while (c < (msg.cubeValue || 1)) {
        const doubler = (msg.cubeOwner === 1) ? -1 : 1;
        m._bg_match_accept_double(doubler);
        c *= 2;
      }
      writeBoard(m, msg.board);
      self.postMessage({
        type: 'board',
        id: msg.id,
        board: readBoard(m),
        restored: true,
        match: {
          cubeValue: m._bg_match_cube_value(),
          cubeOwner: msg.cubeOwner || 0,
          isCrawford: m._bg_match_is_crawford() === 1,
          whiteCanDouble: m._bg_match_can_double(1) === 1,
          blackCanDouble: m._bg_match_can_double(-1) === 1,
        },
      });
      return;
    }

    if (msg.type === 'init') {
      m._bg_init();
      if (typeof msg.matchTarget === 'number') {
        m._bg_match_reset(msg.matchTarget);
      }
      self.postMessage({
        type: 'board',
        id: msg.id,
        board: readBoard(m),
        match: {
          cubeValue: m._bg_match_cube_value(),
          isCrawford: m._bg_match_is_crawford() === 1,
          whiteCanDouble: m._bg_match_can_double(1) === 1,
          blackCanDouble: m._bg_match_can_double(-1) === 1,
        },
      });
      return;
    }

    if (msg.type === 'evalCube') {
      writeBoard(m, msg.board);
      const p = msg.player;
      self.postMessage({
        type: 'cubeEval',
        id: msg.id,
        player: p,
        shouldDouble: m._bg_match_eval_should_double(p) === 1,
        oppTakes: m._bg_match_eval_opp_takes(p) === 1,
      });
      return;
    }

    if (msg.type === 'acceptDouble') {
      m._bg_match_accept_double(msg.doubler);
      self.postMessage({
        type: 'matchUpdate',
        id: msg.id,
        match: {
          cubeValue: m._bg_match_cube_value(),
          isCrawford: m._bg_match_is_crawford() === 1,
          whiteCanDouble: m._bg_match_can_double(1) === 1,
          blackCanDouble: m._bg_match_can_double(-1) === 1,
        },
      });
      return;
    }

    if (msg.type === 'recordWin') {
      const matchWinner = m._bg_match_record_win(msg.winner, msg.points);
      self.postMessage({
        type: 'winRecorded',
        id: msg.id,
        matchWinner,
      });
      return;
    }

    if (msg.type === 'nextGame') {
      m._bg_init();
      m._bg_match_next_game();
      self.postMessage({
        type: 'board',
        id: msg.id,
        board: readBoard(m),
        match: {
          cubeValue: m._bg_match_cube_value(),
          isCrawford: m._bg_match_is_crawford() === 1,
          whiteCanDouble: m._bg_match_can_double(1) === 1,
          blackCanDouble: m._bg_match_can_double(-1) === 1,
        },
      });
      return;
    }

    if (msg.type === 'genMoves') {
      writeBoard(m, msg.board);
      const count = m._bg_gen_moves(msg.d1, msg.d2);
      const legal = readLegalMoves(m, count);

      // Optional Coach analysis for human turn (1-ply fast eval of all legal moves)
      let coach = null;
      if (msg.withCoach && count > 0) {
        const seed = (Math.random() * 0xffffffff) >>> 0 || 1;
        const bestIdx = m._bg_search(4, seed);
        const topCount = m._bg_stat_top_count();
        const topMoves = [];
        for (let i = 0; i < topCount; i++) {
          topMoves.push({
            moveIndex: m._bg_stat_top_move(i),
            equity: m._bg_stat_top_equity(i),
          });
        }
        // Also store 0-ply / quick equity for every legal move so any human choice can be graded
        const moveEquities = [];
        for (let i = 0; i < count; i++) {
          const found = topMoves.find((t) => t.moveIndex === i);
          moveEquities.push(found ? found.equity : m._bg_eval_move(i));
        }
        coach = {
          bestIndex: bestIdx,
          bestEquity: m._bg_stat_equity(),
          topMoves,
          moveEquities,
        };
      }

      self.postMessage({
        type: 'legalMoves',
        id: msg.id,
        d1: msg.d1,
        d2: msg.d2,
        legal,
        coach,
      });
      return;
    }

    if (msg.type === 'applyMove') {
      writeBoard(m, msg.board);
      const count = m._bg_gen_moves(msg.d1, msg.d2);
      if (count === 0) {
        m._bg_pass_turn();
      } else {
        m._bg_apply_move(msg.moveIndex);
      }
      self.postMessage({ type: 'board', id: msg.id, board: readBoard(m) });
      return;
    }

    if (msg.type === 'aiMove') {
      writeBoard(m, msg.board);
      const t0 = performance.now();
      const count = m._bg_gen_moves(msg.d1, msg.d2);
      const legal = readLegalMoves(m, count);

      let chosenIndex = -1;
      let chosenSteps = [];
      let evals = 0;
      let equity = 0;

      if (count === 0) {
        m._bg_pass_turn();
      } else {
        const seed = (Math.random() * 0xffffffff) >>> 0 || 1;
        chosenIndex = m._bg_search(msg.level, seed);
        evals = m._bg_stat_evals();
        equity = m._bg_stat_equity();
        chosenSteps = legal[chosenIndex]?.steps || [];
        m._bg_apply_move(chosenIndex);
      }

      const elapsedMs = performance.now() - t0;
      self.postMessage({
        type: 'aiResult',
        id: msg.id,
        d1: msg.d1,
        d2: msg.d2,
        chosenIndex,
        chosenSteps,
        danced: count === 0,
        board: readBoard(m),
        stats: {
          elapsedMs,
          evals,
          equity,
          legalCount: count,
          boardBytes: m._bg_board_sizeof(),
          moveListBytes: m._bg_movelist_sizeof(),
        },
      });
      return;
    }
  } catch (err) {
    self.postMessage({ type: 'error', id: msg.id, error: String(err) });
  }
};
