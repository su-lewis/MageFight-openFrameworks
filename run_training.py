import glob
import math
import os
import random
import re
import shutil
import struct
import subprocess
import time

EXE_PATH = "bin\\MageFight.exe" if os.name == "nt" else "./bin/MageFight"
NUM_WORKERS = 8               # Match 9800X3D physical cores (use 6 for ultra-quiet)
SELFPLAY_SECONDS = 210        # ~3.5 min self-play per generation
ARENA_WORKERS = 8
ARENA_GAMES_PER_WORKER = 16   # 128 paired games total (64 pairs) — cleaner signal, still < old power
ARENA_EVERY = 2               # Train 2x as fast per Arena pass (now accumulates properly!)
PROMOTE_MIN_Z = 1.15          # ~87% one-sided confidence
PROMOTE_MIN_DECISIVE = 56     # Minimum decisive games before promotion
PROMOTE_MIN_LEAD = 8          # (Unused when enforcing strict z-score below)
BENCHMARK_EVERY = 6
HISTORY_KEEP = 5              # ~80-90k sample pool for smoother Val V (CPU train is still ~4s)

EXPECTED_MFAZ_HDR = (13, 9, 48, 947, 32, 4, 256, 128, 16, 70)
INPUT_DIM = 6563
STRIDE_FLOATS = INPUT_DIM + 1 + 1 + 64 + 64
SAMPLE_BYTES = STRIDE_FLOATS * 4

CHAMPION = "bin/data/Config/ai_value_net.bin"
BOOTSTRAP = "bin/data/Config/spatial_bootstrap.bin"
CANDIDATE = "bin/data/Config/ai_value_net_candidate.bin"
SPATIAL_MAGIC = 0x4D465356
AZ_MAGIC = 0x4D46415A


def is_spatial_champion(path: str) -> bool:
    if not os.path.exists(path):
        return False
    try:
        with open(path, "rb") as f:
            raw = f.read(44)
        if len(raw) < 44:
            return False
        magic, *dims = struct.unpack("<Iiiiiiiiiii", raw)
        return magic == AZ_MAGIC and tuple(dims) == EXPECTED_MFAZ_HDR
    except OSError:
        return False


def get_annealed_heuristic_weight(gen: int) -> float:
    if gen <= 3:
        return 0.85
    if gen <= 12:
        return max(0.15, 0.85 - (gen - 3) * 0.08)
    return max(0.0, 0.15 - (gen - 12) * 0.015)


def cleanup_procs(procs):
    for p in procs:
        if p.poll() is None:
            p.terminate()
    for p in procs:
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()


def get_promotion_count() -> int:
    return len(glob.glob("bin/data/Config/champion_gen_*.bin"))

def run_generation(gen: int):
    promo_idx = max(gen, get_promotion_count() + 1) if get_promotion_count() == 0 else get_promotion_count()
    h_weight = get_annealed_heuristic_weight(promo_idx)
    print(f"\n================ [GENERATION {gen}] ================")
    print(f"Heuristic Weight: {h_weight:.2f} (Neural Net Authority: {(1.0 - h_weight)*100:.1f}%)")

    os.makedirs("bin/data/Config", exist_ok=True)

    # Harvest worker bins and append cleanly to a generation history buffer
    worker_files = sorted(glob.glob("bin/data/Config/selfplay_az_[0-9]*.bin"))
    if worker_files:
        random.shuffle(worker_files)
        hist_name = f"bin/data/Config/selfplay_az_hist_{int(time.time())}.bin"
        with open(hist_name, "wb") as hf:
            for wf in worker_files:
                try:
                    fsize = os.path.getsize(wf)
                    valid_bytes = (fsize // SAMPLE_BYTES) * SAMPLE_BYTES
                    if valid_bytes > 0:
                        with open(wf, "rb") as f:
                            hf.write(f.read(valid_bytes))
                except OSError:
                    pass
        for wf in worker_files:
            try:
                os.remove(wf)
            except OSError:
                pass

    hist_files = sorted(glob.glob("bin/data/Config/selfplay_az_hist_*.bin"))
    for stale in hist_files[:-HISTORY_KEEP]:
        try:
            os.remove(stale)
        except OSError:
            pass

    def _gen_num(path):
        m = re.search(r"champion_gen_(\d+)\.bin$", path)
        return int(m.group(1)) if m else -1

    if os.path.exists(CHAMPION) and not is_spatial_champion(CHAMPION):
        legacy_backup = f"bin/data/Config/ai_value_net_legacy_{int(time.time())}.bin"
        shutil.move(CHAMPION, legacy_backup)
        print(f"[{time.strftime('%H:%M:%S')}] Archived old-architecture champion to {legacy_backup}")

    past_checkpoints = [
        p for p in sorted(glob.glob("bin/data/Config/champion_gen_*.bin"), key=_gen_num)
        if is_spatial_champion(p)
    ][-8:]

    print(f"[{time.strftime('%H:%M:%S')}] Spawning {NUM_WORKERS} headless self-play workers for {SELFPLAY_SECONDS}s...")
    procs = []
    w1_log_f = open("bin/data/Config/worker1.log", "w")
    try:
        for wid in range(1, NUM_WORKERS + 1):
            env = os.environ.copy()
            env["MAGEFIGHT_HEADLESS"] = "1"
            env["MAGEFIGHT_SELFPLAY"] = "1"
            env["MAGEFIGHT_WORKER_ID"] = str(wid)
            env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)

            # Balanced role mapping for 8 workers: 1-4 self-play, 5-6 BeamBot, 7 FSP, 8 Explorer
            if wid == 7 and past_checkpoints:
                env["MAGEFIGHT_OPPONENT_NET"] = random.choice(past_checkpoints)
            elif wid in (5, 6):
                env["MAGEFIGHT_OPPONENT_BEAM"] = "1"
                env["MAGEFIGHT_HEURISTIC_WEIGHT"] = "1.0"
            elif wid == 8:
                env["MAGEFIGHT_EXPLORE"] = "1"

            out_target = w1_log_f if wid == 1 else subprocess.DEVNULL
            err_target = w1_log_f if wid == 1 else subprocess.DEVNULL
            procs.append(
                subprocess.Popen(
                    [EXE_PATH],
                    env=env,
                    stdout=out_target,
                    stderr=err_target,
                )
            )
        time.sleep(SELFPLAY_SECONDS)
        crashed = [(i + 1, p.poll()) for i, p in enumerate(procs) if p.poll() is not None]
        if crashed:
            print(f"[{time.strftime('%H:%M:%S')}] Warning: workers exited early: {crashed} (check bin/data/Config/worker1.log)")
    finally:
        print(f"[{time.strftime('%H:%M:%S')}] Stopping workers and syncing logs...")
        cleanup_procs(procs)
        w1_log_f.close()

    data_files = glob.glob("bin/data/Config/selfplay_az*.bin")
    total_bytes = sum(os.path.getsize(f) for f in data_files)
    total_samples = total_bytes // SAMPLE_BYTES
    print(f"[{time.strftime('%H:%M:%S')}] Pool has ~{total_samples} samples across {len(data_files)} buffer files.")

    if total_samples < 200:
        print("Warning: Insufficient samples harvested. Retrying self-play...")
        return

    print(f"[{time.strftime('%H:%M:%S')}] Training candidate neural network...")
    py_exe = "python" if os.name == "nt" else "python3"
    train_res = subprocess.run([py_exe, "train_value_net.py"])
    if train_res.returncode != 0 or not os.path.exists(CANDIDATE):
        print("Training failed or produced no candidate weights.")
        return

    if not is_spatial_champion(CHAMPION):
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        print(f"[{time.strftime('%H:%M:%S')}] Initial spatial champion created and saved to {CHAMPION}!")
        return

    # Save Arena electricity by running the gauntlet every ARENA_EVERY generations
    # (keep training from the latest candidate weights between gauntlets)
    if gen % ARENA_EVERY != 0:
        shutil.copy2(CANDIDATE, BOOTSTRAP)
        os.remove(CANDIDATE)
        print(f"[{time.strftime('%H:%M:%S')}] Skipping Arena this gen (runs every {ARENA_EVERY} gens).")
        return

    total_arena_target = ARENA_WORKERS * ARENA_GAMES_PER_WORKER
    arena_base_seed = random.randint(1, 0x7FFFFFFF)
    print(f"[{time.strftime('%H:%M:%S')}] Running {total_arena_target}-game Paired Arena Gauntlet...")

    arena_procs = []
    proc_outputs = {}

    try:
        half_workers = max(1, ARENA_WORKERS // 2)
        for wid in range(1, ARENA_WORKERS + 1):
            pair_idx = (wid - 1) % half_workers
            is_swapped = (wid > half_workers)

            arena_env = os.environ.copy()
            arena_env["MAGEFIGHT_HEADLESS"] = "1"
            arena_env["MAGEFIGHT_ARENA"] = "1"
            if is_swapped:
                arena_env["MAGEFIGHT_ARENA_SWAP"] = "1"
            arena_env["MAGEFIGHT_ARENA_GAMES"] = str(ARENA_GAMES_PER_WORKER)
            arena_env["MAGEFIGHT_ARENA_SEED"] = str((arena_base_seed + pair_idx * 100003) & 0xFFFFFFFF)
            arena_env["MAGEFIGHT_WORKER_ID"] = str(gen * 100 + wid)
            arena_env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)

            p = subprocess.Popen(
                [EXE_PATH],
                env=arena_env,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
            )
            arena_procs.append(p)
            proc_outputs[p] = ""


       # Wait for all arena games to finish with a 720-second total timeout
        arena_deadline = time.time() + 720.0
        for p in arena_procs:
            remaining_time = max(1.0, arena_deadline - time.time())
            try:
                out, _ = p.communicate(timeout=remaining_time)
                proc_outputs[p] = out
            except subprocess.TimeoutExpired:
                p.terminate()
                try:
                    out, _ = p.communicate(timeout=2.0)
                    proc_outputs[p] = out or ""
                except Exception:
                    p.kill()
                    proc_outputs[p] = ""

    finally:
        cleanup_procs(arena_procs)

    # Correct tally: Account for MAGEFIGHT_ARENA_SWAP
    total_cand_wins = 0
    total_base_wins = 0
    total_draws = 0

    for p, out in proc_outputs.items():
        if not out:
            continue
        matches = re.findall(r"Baseline\(P0\): (\d+) \| Candidate\(P1\): (\d+) \| Draws: (\d+)", out)
        if matches:
            base_w, cand_w, dr = map(int, matches[-1])
            total_base_wins += base_w
            total_cand_wins += cand_w
            total_draws += dr

    total_played = total_cand_wins + total_base_wins + total_draws
    cand_score = (100.0 * (total_cand_wins + 0.5 * total_draws) / total_played) if total_played > 0 else 0.0
    decisive_played = total_cand_wins + total_base_wins
    decisive_rate = (100.0 * total_cand_wins / decisive_played) if decisive_played > 0 else 0.0

    print(
        f"[{time.strftime('%H:%M:%S')}] Arena Result ({total_played} paired games): "
        f"Champion={total_base_wins} | Candidate={total_cand_wins} | Draws={total_draws} "
        f"| Candidate Score: {cand_score:.2f}% | Decisive Winrate: {decisive_rate:.2f}%"
    )

    # Promote if statistically significant lead achieved, OR at least +6 net lead with >=54% decisive winrate
    z_score = ((total_cand_wins - total_base_wins) / math.sqrt(decisive_played)) if decisive_played > 0 else 0.0
    net_lead = total_cand_wins - total_base_wins
    # Require enough games played and strict statistical significance
    min_arena_games = int(total_arena_target * 0.80)
    should_promote = (total_played >= min_arena_games) and (decisive_played >= PROMOTE_MIN_DECISIVE) and (
        z_score >= PROMOTE_MIN_Z
    )

    if should_promote:
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        if os.path.exists(BOOTSTRAP):
            try:
                os.remove(BOOTSTRAP)
            except OSError:
                pass
        print(f"[{time.strftime('%H:%M:%S')}] 🎉 PROMOTION: Candidate defeated the Champion ({total_cand_wins} vs {total_base_wins}, z={z_score:.2f})! New Champion saved.")
    else:
        for stale in (CANDIDATE, BOOTSTRAP):
            if os.path.exists(stale):
                try:
                    os.remove(stale)
                except OSError:
                    pass
        print(f"[{time.strftime('%H:%M:%S')}] ❌ Candidate did not meet z>={PROMOTE_MIN_Z:.2f} (got z={z_score:.2f}, decisive={decisive_played}). Retaining current champion.")

    if gen % BENCHMARK_EVERY == 0 and is_spatial_champion(CHAMPION):
        run_beam_benchmark(gen)


def run_beam_benchmark(gen: int):
    games_per_worker = 10  # 140 paired games total (70 pairs)
    base_seed = random.randint(1, 0x7FFFFFFF)
    print(f"[{time.strftime('%H:%M:%S')}] Running {ARENA_WORKERS * games_per_worker}-game Anchor Benchmark: Champion vs Pure Beam Bot...")
    procs, outputs = [], {}
    try:
        half = max(1, ARENA_WORKERS // 2)
        for wid in range(1, ARENA_WORKERS + 1):
            pair_idx = (wid - 1) % half
            env = os.environ.copy()
            env["MAGEFIGHT_HEADLESS"] = "1"
            env["MAGEFIGHT_ARENA"] = "1"
            env["MAGEFIGHT_ARENA_VS_BEAM"] = "1"
            env["MAGEFIGHT_HEURISTIC_WEIGHT"] = "1.0"
            if wid > half:
                env["MAGEFIGHT_ARENA_SWAP"] = "1"
            env["MAGEFIGHT_ARENA_GAMES"] = str(games_per_worker)
            env["MAGEFIGHT_ARENA_SEED"] = str((base_seed + pair_idx * 100003) & 0xFFFFFFFF)
            env["MAGEFIGHT_WORKER_ID"] = str(gen * 1000 + wid)
            p = subprocess.Popen([EXE_PATH], env=env, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            procs.append(p)
            outputs[p] = ""

        deadline = time.time() + 600.0
        for p in procs:
            try:
                out, _ = p.communicate(timeout=max(1.0, deadline - time.time()))
                outputs[p] = out or ""
            except subprocess.TimeoutExpired:
                p.kill()
                outputs[p] = ""
    finally:
        cleanup_procs(procs)

    beam_w, champ_w, draws = 0, 0, 0
    for out in outputs.values():
        m = re.findall(r"Baseline\(P0\): (\d+) \| Candidate\(P1\): (\d+) \| Draws: (\d+)", out)
        if m:
            bw, cw, dr = map(int, m[-1])
            beam_w += bw
            champ_w += cw
            draws += dr
    tot = champ_w + beam_w + draws
    score = (100.0 * (champ_w + 0.5 * draws) / tot) if tot > 0 else 0.0
    dec_rate = (100.0 * champ_w / (champ_w + beam_w)) if (champ_w + beam_w) > 0 else 0.0
    print(
        f"[{time.strftime('%H:%M:%S')}] 📊 Anchor Benchmark ({tot} games): "
        f"Champion={champ_w} | BeamBot={beam_w} | Draws={draws} "
        f"| Champion Score: {score:.2f}% | Decisive Winrate: {dec_rate:.2f}%"
    )


def get_latest_generation_number():
    checkpoints = glob.glob("bin/data/Config/champion_gen_*.bin")
    max_gen = 0
    for path in checkpoints:
        m = re.search(r"champion_gen_(\d+)\.bin$", path)
        if m:
            max_gen = max(max_gen, int(m.group(1)))
    if max_gen > 0:
        return max_gen + 1
    if is_spatial_champion(CHAMPION):
        return 2
    return 1


if __name__ == "__main__":
    gen = get_latest_generation_number()
    print(f"Starting AlphaZero training pipeline on Generation {gen}...")
    try:
        while True:
            run_generation(gen)
            gen += 1
    except KeyboardInterrupt:
        print("\nPipeline stopped by user. Active champion remains in bin/data/Config/ai_value_net.bin")