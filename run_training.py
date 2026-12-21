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
NUM_WORKERS = 8               # 1 worker per physical core on 9800X3D (less L3 thrashing & fan noise)
SELFPLAY_SECONDS = int(os.environ.get("MAGEFIGHT_SELFPLAY_SECONDS", "210"))
ARENA_WORKERS = 4             # Quieter fans during Arena evaluation
ARENA_GAMES_PER_WAVE = 16     # Still 64 paired games per wave (32 pairs)
ARENA_MAX_WAVES = 4           # Up to 256 paired games total, early-stops on SPRT
ARENA_EVERY = 2               # Run Arena every 2 generations
BENCHMARK_EVERY = 6           # Anchor benchmark every 6 generations
HISTORY_KEEP = 6              # Limit stale policy-target reuse while retaining replay diversity

EXPECTED_MFWD_HDR = (13, 9, 48, 947, 64, 4, 256, 128, 16, 70, 4)
EXPECTED_MFAZ_HDR = (13, 9, 48, 947, 64, 4, 256, 128, 16, 70)

def _low_prio():
    if os.name != "nt":
        try:
            os.nice(10)
        except OSError:
            pass

INPUT_DIM = 6563
AUX_DIM = 4
MAX_POL_STORED = 64
STRIDE_FLOATS = INPUT_DIM + 1 + AUX_DIM + 1 + MAX_POL_STORED + MAX_POL_STORED  # 6697
SAMPLE_BYTES = STRIDE_FLOATS * 4  # 26788

CHAMPION = "bin/data/Config/ai_value_net.bin"
BOOTSTRAP = "bin/data/Config/spatial_bootstrap.bin"
CANDIDATE = "bin/data/Config/ai_value_net_candidate.bin"

MFWD_MAGIC = 0x4D465744
MFAZ_MAGIC = 0x4D46415A

SPRT_ELO0 = 0.0
SPRT_ELO1 = 40.0
SPRT_BOUND = math.log((1.0 - 0.05) / 0.05)  # +2.944 (95% confidence)


def sprt_llr(wins: int, losses: int, draws: int, elo0: float = SPRT_ELO0, elo1: float = SPRT_ELO1) -> float:
    n = wins + losses + draws
    if n <= 0:
        return 0.0
    p0 = 1.0 / (1.0 + 10.0 ** (-elo0 / 400.0))
    p1 = 1.0 / (1.0 + 10.0 ** (-elo1 / 400.0))
    # Exact Bernoulli LLR on effective decisive score (safe even when empirical var == 0)
    w_eff = wins + 0.5 * draws
    l_eff = losses + 0.5 * draws
    return (
        w_eff * math.log(p1 / p0)
        + l_eff * math.log((1.0 - p1) / (1.0 - p0))
    )


def is_spatial_champion(path: str) -> bool:
    if not os.path.exists(path):
        return False
    try:
        with open(path, "rb") as f:
            raw = f.read(48)
        if len(raw) < 44:
            return False
        magic = struct.unpack("<I", raw[:4])[0]
        if magic == MFWD_MAGIC and len(raw) >= 48:
            dims = struct.unpack("<iiiiiiiiiii", raw[4:48])
            return tuple(dims) == EXPECTED_MFWD_HDR
        elif magic == MFAZ_MAGIC:
            dims = struct.unpack("<iiiiiiiiii", raw[4:44])
            return tuple(dims) == EXPECTED_MFAZ_HDR
        return False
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
    promo_idx = get_promotion_count() + 1
    h_weight = get_annealed_heuristic_weight(promo_idx)
    print(f"\n================ [GENERATION {gen}] ================")
    print(f"BeamBot fallback heuristic weight: {h_weight:.2f} | 4A-MCTS uses network policy/value when available")

    os.makedirs("bin/data/Config", exist_ok=True)

    worker_files = sorted(glob.glob("bin/data/Config/selfplay_mfwd_[0-9]*.bin"))
    if worker_files:
        random.shuffle(worker_files)
        hist_name = f"bin/data/Config/selfplay_mfwd_hist_{int(time.time())}.bin"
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

    hist_files = sorted(glob.glob("bin/data/Config/selfplay_mfwd_hist_*.bin"))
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

            # AlphaStar-style League & Population Worker Distribution
            if wid == 5:
                # Scripted Aggro Rusher
                env["MAGEFIGHT_OPPONENT_ARCHETYPE"] = "AGGRO"
            elif wid == 6:
                # Scripted Wall Fortress / Stall
                env["MAGEFIGHT_OPPONENT_ARCHETYPE"] = random.choice(["FORTRESS", "SWARM", "EXHAUST"])
            elif wid == 7 and past_checkpoints:
                # Hall of Fame past champion
                env["MAGEFIGHT_OPPONENT_NET"] = random.choice(past_checkpoints)
            elif wid == 8:
                # High-entropy exploration worker
                env["MAGEFIGHT_EXPLORE"] = "1"

            out_target = w1_log_f if wid == 1 else subprocess.DEVNULL
            err_target = w1_log_f if wid == 1 else subprocess.DEVNULL
            procs.append(
                subprocess.Popen(
                    [EXE_PATH],
                    env=env,
                    stdout=out_target,
                    stderr=err_target,
                    preexec_fn=_low_prio if os.name != "nt" else None,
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

    data_files = glob.glob("bin/data/Config/selfplay_mfwd*.bin")
    total_bytes = sum(os.path.getsize(f) for f in data_files)
    total_samples = total_bytes // SAMPLE_BYTES
    print(f"[{time.strftime('%H:%M:%S')}] Pool has ~{total_samples} samples across {len(data_files)} buffer files.")

    if os.environ.get("MAGEFIGHT_COLLECT_ONLY") == "1":
        print(f"[{time.strftime('%H:%M:%S')}] Collection-only run complete; skipping training and Arena.")
        return

    if total_samples < 200:
        print("Warning: Insufficient samples harvested. Retrying self-play...")
        return

    print(f"[{time.strftime('%H:%M:%S')}] Training candidate neural network (MFWD)...")
    py_exe = "python3" if os.name != "nt" else "python"
    train_res = subprocess.run([py_exe, "train_value_net.py"])
    if train_res.returncode != 0 or not os.path.exists(CANDIDATE):
        print("Training failed or produced no candidate weights.")
        return

    if not is_spatial_champion(CHAMPION):
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        print(f"[{time.strftime('%H:%M:%S')}] Initial spatial champion created and saved to {CHAMPION}!")
        return

    if gen % ARENA_EVERY != 0:
        shutil.copy2(CANDIDATE, BOOTSTRAP)
        os.remove(CANDIDATE)
        print(f"[{time.strftime('%H:%M:%S')}] Skipping Arena this gen (accumulating for gen {gen + 1}).")
        return

    arena_base_seed = random.randint(1, 0x7FFFFFFF)
    print(f"[{time.strftime('%H:%M:%S')}] Running Sequential Paired SPRT Arena (up to {ARENA_MAX_WAVES * ARENA_WORKERS * ARENA_GAMES_PER_WAVE} games)...")

    total_cand_wins = 0
    total_base_wins = 0
    total_draws = 0
    llr = 0.0
    half_workers = max(1, ARENA_WORKERS // 2)

    for wave in range(ARENA_MAX_WAVES):
        arena_procs = []
        proc_outputs = {}
        wave_seed = (arena_base_seed + wave * 10000019) & 0xFFFFFFFF
        try:
            for wid in range(1, ARENA_WORKERS + 1):
                pair_idx = (wid - 1) % half_workers
                is_swapped = (wid > half_workers)

                arena_env = os.environ.copy()
                arena_env["MAGEFIGHT_HEADLESS"] = "1"
                arena_env["MAGEFIGHT_ARENA"] = "1"
                if is_swapped:
                    arena_env["MAGEFIGHT_ARENA_SWAP"] = "1"
                arena_env["MAGEFIGHT_ARENA_GAMES"] = str(ARENA_GAMES_PER_WAVE)
                arena_env["MAGEFIGHT_ARENA_SEED"] = str((wave_seed + pair_idx * 100003) & 0xFFFFFFFF)
                arena_env["MAGEFIGHT_WORKER_ID"] = str(gen * 1000 + wave * 100 + wid)
                arena_env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)

                p = subprocess.Popen(
                    [EXE_PATH],
                    env=arena_env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.DEVNULL,
                    text=True,
                    preexec_fn=_low_prio if os.name != "nt" else None,
                )
                arena_procs.append(p)
                proc_outputs[p] = ""

            wave_deadline = time.time() + 300.0
            for p in arena_procs:
                remaining_time = max(1.0, wave_deadline - time.time())
                try:
                    out, _ = p.communicate(timeout=remaining_time)
                    proc_outputs[p] = out or ""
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
        llr = sprt_llr(total_cand_wins, total_base_wins, total_draws)
        cand_score = (100.0 * (total_cand_wins + 0.5 * total_draws) / total_played) if total_played > 0 else 0.0
        print(
            f"[{time.strftime('%H:%M:%S')}] Wave {wave + 1}/{ARENA_MAX_WAVES} ({total_played} games): "
            f"Champion={total_base_wins} | Candidate={total_cand_wins} | Draws={total_draws} "
            f"| Score={cand_score:.2f}% | LLR={llr:.2f}"
        )
        if abs(llr) >= SPRT_BOUND and (total_cand_wins + total_base_wins) >= 40:
            break

    total_played = total_cand_wins + total_base_wins + total_draws
    if total_played == 0:
        print(f"[{time.strftime('%H:%M:%S')}] ⚠️ Arena produced 0 games (check champion/candidate header match!). Skipping decision.")
        return
    cand_score = 100.0 * (total_cand_wins + 0.5 * total_draws) / total_played
    decisive_played = total_cand_wins + total_base_wins
    decisive_rate = (100.0 * total_cand_wins / decisive_played) if decisive_played > 0 else 0.0

    print(
        f"[{time.strftime('%H:%M:%S')}] Arena Result ({total_played} paired games): "
        f"Champion={total_base_wins} | Candidate={total_cand_wins} | Draws={total_draws} "
        f"| Candidate Score: {cand_score:.2f}% | Decisive Winrate: {decisive_rate:.2f}%"
    )

    should_promote = (decisive_played >= 40) and (llr >= SPRT_BOUND)
    should_reject = (llr <= -SPRT_BOUND)

    if should_promote:
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        if os.path.exists(BOOTSTRAP):
            try:
                os.remove(BOOTSTRAP)
            except OSError:
                pass
        print(f"[{time.strftime('%H:%M:%S')}] 🎉 SPRT PROMOTION: Candidate defeated Champion ({total_cand_wins} vs {total_base_wins}, LLR={llr:.2f})! New Champion saved.")
    elif should_reject:
        for stale in (CANDIDATE, BOOTSTRAP):
            if os.path.exists(stale):
                try:
                    os.remove(stale)
                except OSError:
                    pass
        print(f"[{time.strftime('%H:%M:%S')}] ❌ SPRT REJECT (LLR={llr:.2f} <= {-SPRT_BOUND:.2f}). Reverting to current champion.")
    else:
        shutil.move(CANDIDATE, BOOTSTRAP)
        print(f"[{time.strftime('%H:%M:%S')}] ⏳ SPRT Inconclusive (LLR={llr:.2f}, decisive={decisive_played}). Continuing from candidate.")

    if gen % BENCHMARK_EVERY == 0 and is_spatial_champion(CHAMPION):
        run_beam_benchmark(gen)


def run_beam_benchmark(gen: int):
    games_per_worker = 10
    base_seed = random.randint(1, 0x7FFFFFFF)
    print(f"[{time.strftime('%H:%M:%S')}] Running benchmark: Champion vs BeamBot...")
    procs, outputs = [], {}
    try:
        half = max(1, ARENA_WORKERS // 2)
        for wid in range(1, ARENA_WORKERS + 1):
            pair_idx = (wid - 1) % half
            env = os.environ.copy()
            env["MAGEFIGHT_HEADLESS"] = "1"
            env["MAGEFIGHT_ARENA"] = "1"
            env["MAGEFIGHT_ARENA_VS_BEAM"] = "1"
            env["MAGEFIGHT_HEURISTIC_WEIGHT"] = "0.0"
            if wid > half:
                env["MAGEFIGHT_ARENA_SWAP"] = "1"
            env["MAGEFIGHT_ARENA_GAMES"] = str(games_per_worker)
            env["MAGEFIGHT_ARENA_SEED"] = str((base_seed + pair_idx * 100003) & 0xFFFFFFFF)
            env["MAGEFIGHT_WORKER_ID"] = str(gen * 1000 + wid)
            p = subprocess.Popen(
                [EXE_PATH],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                preexec_fn=_low_prio if os.name != "nt" else None,
            )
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
    print(f"[{time.strftime('%H:%M:%S')}] 📊 Benchmark Result: Champion={champ_w} | BeamBot={beam_w} | Draws={draws} | Score: {score:.2f}%")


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
            if os.environ.get("MAGEFIGHT_COLLECT_ONLY") == "1":
                break
            gen += 1
    except KeyboardInterrupt:
        print("\nPipeline stopped by user. Active champion remains in bin/data/Config/ai_value_net.bin")