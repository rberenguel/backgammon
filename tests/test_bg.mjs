import assert from 'node:assert/strict';
import createBgEngine from '../web/wasm/bg_engine.mjs';

const mod = await createBgEngine();

console.log(`Board struct size: ${mod._bg_board_sizeof()} bytes`);
console.log(`MoveList struct size: ${(mod._bg_movelist_sizeof() / 1024).toFixed(1)} KB`);
assert.equal(mod._bg_board_sizeof(), 32);

// 1. Initial setup pip counts (standard Backgammon = 167 pips each)
mod._bg_init();
assert.equal(mod._bg_get_pip_count(1), 167, 'White starting pip count = 167');
assert.equal(mod._bg_get_pip_count(-1), 167, 'Black starting pip count = 167');
assert.equal(mod._bg_is_pure_race(), 0);

// Opening roll 3-1 for White: classic 8/5 6/5 (makes the 5-point!) should be #1 on 1-ply
const count31 = mod._bg_gen_moves(3, 1);
assert.ok(count31 >= 12, `Expected >=12 legal moves for opening 3-1, got ${count31}`);
const best31 = mod._bg_search(4, 1);
const steps31 = [];
for (let s = 0; s < mod._bg_move_step_count(best31); s++) {
  steps31.push(`${mod._bg_move_step_from(best31, s)}/${mod._bg_move_step_to(best31, s)}`);
}
console.log(`✓ Opening 3-1 best move (Level 4): ${steps31.join(' ')} (equity=${mod._bg_stat_equity().toFixed(3)}, evals=${mod._bg_stat_evals()})`);
assert.ok(steps31.includes('8/5') && steps31.includes('6/5'), `Expected 8/5 6/5 for 3-1, got ${steps31.join(' ')}`);

// 2. Bar entry & danced test: White on bar, Black owns 19..24 -> 0 legal moves!
mod._bg_init();
for (let i = 1; i <= 24; i++) mod._bg_set_point(i, 0);
for (let i = 19; i <= 24; i++) mod._bg_set_point(i, -2);
mod._bg_set_point(6, 14);
mod._bg_set_meta(1, 0, 0, 3, 1); // White has 1 on bar
assert.equal(mod._bg_gen_moves(4, 2), 0, 'Closed board must yield 0 legal moves (dance)');
console.log('✓ Closed-board bar dance passed');

// 3. Must-use-higher-die rule: White at point 6, Black blocks 3 and 2 (points 3,2 have -2), roll 5-2:
//    Using 5 -> 6/1 (legal), using 2 -> 6/4 (legal, then 4-5 illegal). Both single-die options exist -> MUST use 5!
mod._bg_init();
for (let i = 1; i <= 24; i++) mod._bg_set_point(i, 0);
mod._bg_set_point(6, 1);
mod._bg_set_point(3, -2);
mod._bg_set_point(2, -2);
mod._bg_set_meta(0, 0, 14, 11, 1);
const cHigh = mod._bg_gen_moves(5, 2);
// Wait: White has 14 borne off and 1 on point 6, so all_in_home is true!
// 6/1 uses 5, then 1/off uses 2! So both dice ARE usable (2 steps)!
assert.equal(cHigh, 1);
assert.equal(mod._bg_move_step_count(0), 2, 'Should bear off in 2 steps (6/1 1/0)');

// Now put a White checker on point 10 so not in home, block 1, 5, 8 -> roll 5-2: 10/5 blocked, 10/8 blocked?
// Let's block 4 and 3, White at 10, roll 5-2: 10/5 (die 5) -> 5/3 blocked; 10/8 (die 2) -> 8/3 blocked.
// Both single-die plays possible, neither allows 2nd die -> MUST play die 5 (10/5)!
for (let i = 1; i <= 24; i++) mod._bg_set_point(i, 0);
mod._bg_set_point(10, 1);
mod._bg_set_point(3, -2);
mod._bg_set_meta(0, 0, 14, 13, 1);
const cMustHigh = mod._bg_gen_moves(5, 2);
assert.equal(cMustHigh, 1);
assert.equal(mod._bg_move_step_count(0), 1);
assert.equal(mod._bg_move_step_die(0, 0), 5, 'Must play higher die (5) when only one die can be played');
console.log('✓ Must-use-higher-die & bear-off rules passed');

// 4. Doubles (4 moves) check
mod._bg_init();
const c66 = mod._bg_gen_moves(6, 6);
assert.ok(c66 > 0);
assert.equal(mod._bg_move_step_count(0), 4, 'Opening 6-6 must use 4 steps');
console.log(`✓ Doubles 6-6 generated ${c66} distinct 4-step plays`);

// 5. Full self-play match: Level 4 (Strong) vs Level 1 (Novice) over 20 games
let rng = 1234567;
const nextDie = () => {
  rng = (Math.imul(rng, 1664525) + 1013904223) >>> 0;
  return (rng % 6) + 1;
};

function playMatch(whiteLevel, blackLevel) {
  mod._bg_init();
  let plies = 0;
  while (mod._bg_game_result() === 0 && plies < 400) {
    const d1 = nextDie();
    const d2 = nextDie();
    const cnt = mod._bg_gen_moves(d1, d2);
    if (cnt === 0) {
      mod._bg_pass_turn();
    } else {
      const lvl = mod._bg_get_turn() === 1 ? whiteLevel : blackLevel;
      const best = mod._bg_search(lvl, plies * 37 + 1);
      mod._bg_apply_move(best);
    }
    plies++;
  }
  return mod._bg_game_result();
}

const tMatch = performance.now();
let l4Pts = 0, l1Pts = 0, l4Wins = 0;
const games = 20;
for (let g = 0; g < games; g++) {
  const l4IsWhite = g % 2 === 0;
  const res = playMatch(l4IsWhite ? 4 : 1, l4IsWhite ? 1 : 4);
  assert.notEqual(res, 0, 'Game must finish');
  const l4Score = l4IsWhite ? res : -res;
  if (l4Score > 0) { l4Wins++; l4Pts += l4Score; }
  else { l1Pts += -l4Score; }
}
const dtMatch = performance.now() - tMatch;
console.log(
  `✓ 20-game match (Level 4 vs Level 1): Level 4 won ${l4Wins}/${games} games ` +
  `(points ${l4Pts}–${l1Pts}) in ${dtMatch.toFixed(0)} ms`
);
assert.ok(l4Pts > l1Pts, `Expected Level 4 to outscore Level 1, got ${l4Pts} vs ${l1Pts}`);

// 6. Doubling Cube & Crawford Rule check
mod._bg_match_reset(5);
assert.equal(mod._bg_match_can_double(1), 1);
assert.equal(mod._bg_match_is_crawford(), 0);
mod._bg_match_accept_double(1); // White doubles, Black accepts -> cube=2, Black owns
assert.equal(mod._bg_match_cube_value(), 2);
assert.equal(mod._bg_match_can_double(1), 0, 'White cannot redouble when Black owns cube');
assert.equal(mod._bg_match_can_double(-1), 1, 'Black owns cube and can redouble');

// White reaches 4-0 in a 5-point match -> next game MUST be Crawford (no doubling!)
assert.equal(mod._bg_match_record_win(1, 4), 0);
mod._bg_match_next_game();
assert.equal(mod._bg_match_is_crawford(), 1, '4-0 in 5pt match triggers Crawford game');
assert.equal(mod._bg_match_can_double(1), 0, 'No doubling in Crawford game');
assert.equal(mod._bg_match_can_double(-1), 0, 'No doubling in Crawford game');

// After Crawford game (say Black wins 1pt -> 4-1), post-Crawford resumes doubling for Black!
assert.equal(mod._bg_match_record_win(-1, 1), 0);
mod._bg_match_next_game();
assert.equal(mod._bg_match_is_crawford(), 0, 'Post-Crawford game allows doubling again');
assert.equal(mod._bg_match_can_double(-1), 1, 'Black can double post-Crawford');
assert.equal(mod._bg_match_can_double(1), 0, 'White has dead cube at 1-away');
console.log('✓ Doubling Cube, dead-cube, and Crawford Rule passed');
