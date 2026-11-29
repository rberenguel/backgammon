import fs from 'node:fs';
import createBgEngine from '../web/wasm/bg_engine.mjs';

const mod = await createBgEngine();

function readBoard() {
  const pts = [];
  for (let i = 1; i <= 24; i++) pts.push(mod._bg_get_point(i));
  return {
    pts,
    wb: mod._bg_get_white_bar(),
    bb: mod._bg_get_black_bar(),
    wo: mod._bg_get_white_off(),
    bo: mod._bg_get_black_off(),
    turn: mod._bg_get_turn(),
  };
}

// Convert a board where `turn` just moved (so it's now opponent's turn) to gnubg 2x25
// from the perspective of the player who is NOW on roll (opponent).
function toGnubg(b) {
  const white = new Array(25).fill(0);
  const black = new Array(25).fill(0);
  for (let pt = 1; pt <= 24; pt++) {
    const v = b.pts[pt - 1];
    if (v > 0) white[pt - 1] = v;
    else if (v < 0) black[24 - pt] = -v;
  }
  white[24] = b.wb;
  black[24] = b.bb;
  // gnubg_nn: board[1] is player on roll, board[0] is opponent
  return b.turn === 1 ? [black, white] : [white, black];
}

const levels = [2, 3, 4];
const out = {};

for (const lvl of levels) {
  let rng = 9876543 + lvl * 1337;
  const nextDie = () => {
    rng = (Math.imul(rng, 1664525) + 1013904223) >>> 0;
    return (rng % 6) + 1;
  };

  const decisions = [];
  const GAMES = 8;

  for (let g = 0; g < GAMES; g++) {
    mod._bg_init();
    let plies = 0;
    while (mod._bg_game_result() === 0 && plies < 300) {
      const d1 = nextDie();
      const d2 = nextDie();
      const before = readBoard();
      const cnt = mod._bg_gen_moves(d1, d2);
      if (cnt === 0) {
        mod._bg_pass_turn();
        plies++;
        continue;
      }

      const chosen = mod._bg_search(lvl, plies * 53 + g * 17 + 1);

      if (cnt > 1) {
        // Record all candidate end-boards for gnubg scoring
        const candidates = [];
        for (let i = 0; i < cnt; i++) {
          // Restore before, generate, apply i
          mod._bg_init();
          for (let p = 1; p <= 24; p++) mod._bg_set_point(p, before.pts[p - 1]);
          mod._bg_set_meta(before.wb, before.bb, before.wo, before.bo, before.turn);
          mod._bg_gen_moves(d1, d2);
          mod._bg_apply_move(i);
          candidates.push(toGnubg(readBoard()));
        }
        decisions.push({ chosen, candidates });
      }

      // Restore & apply chosen move
      mod._bg_init();
      for (let p = 1; p <= 24; p++) mod._bg_set_point(p, before.pts[p - 1]);
      mod._bg_set_meta(before.wb, before.bb, before.wo, before.bo, before.turn);
      mod._bg_gen_moves(d1, d2);
      mod._bg_apply_move(chosen);
      plies++;
    }
  }
  out[`level_${lvl}`] = decisions;
}

fs.writeFileSync('/tmp/bg_bench_decisions.json', JSON.stringify(out));
console.log('Exported decisions:', Object.fromEntries(Object.entries(out).map(([k, v]) => [k, v.length])));
