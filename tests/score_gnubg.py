import json
import gnubg_nn

def eq_from_probs(p):
    # p = (pWin, pWinG, pWinBG, pLoseG, pLoseBG) for player ON ROLL (opponent after our move)
    return 2.0 * p[0] - 1.0 + (p[1] - p[3]) + (p[2] - p[4])

with open('/tmp/bg_bench_decisions.json') as f:
    data = json.load(f)

for key, decisions in data.items():
    total_loss = 0.0
    blunders = 0
    best_matches = 0
    for dec in decisions:
        chosen = dec['chosen']
        # Evaluate each candidate end-state from mover's perspective = -eq(opponent on roll)
        eqs = [-eq_from_probs(gnubg_nn.probabilities(b, 0)) for b in dec['candidates']]
        best_eq = max(eqs)
        chosen_eq = eqs[chosen]
        loss = max(0.0, best_eq - chosen_eq)
        total_loss += loss
        if loss < 0.001:
            best_matches += 1
        if loss >= 0.080:
            blunders += 1
    n = len(decisions)
    avg_loss = total_loss / n if n else 0.0
    pr = avg_loss * 500.0
    print(
        f"{key}: PR = {pr:5.1f}  |  avg loss = {avg_loss:.4f}  |  "
        f"best = {best_matches}/{n} ({100*best_matches/n:.0f}%)  |  "
        f"blunders (>=0.08) = {blunders}/{n} ({100*blunders/n:.0f}%)"
    )
