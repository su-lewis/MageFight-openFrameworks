import os
import shutil
import struct
import numpy as np

CHAMPION = "bin/data/Config/ai_value_net.bin"
BACKUP = "bin/data/Config/champion_gen_87_mfsv_backup.bin"

OLD_MAGIC = 0x4D465356  # "MFSV"
NEW_MAGIC = 0x4D46415A  # "MFAZ"

EXPECTED_MFSV = (13, 9, 48, 947, 16, 4, 128, 64)
EXPECTED_FLOATS = 199637
POL_K = 8
POL_CARDS = 70


def migrate():
    if not os.path.exists(CHAMPION):
        raise FileNotFoundError(f"Missing {CHAMPION}")

    with open(CHAMPION, "rb") as f:
        data = f.read()

    if len(data) < 36:
        raise ValueError("File too small")

    magic = struct.unpack("<I", data[:4])[0]
    if magic == NEW_MAGIC:
        print("ai_value_net.bin is already in MFAZ Policy+Value format.")
        return
    if magic != OLD_MAGIC:
        raise ValueError(f"Expected MFSV magic 0x{OLD_MAGIC:08X}, got 0x{magic:08X}")

    hdr = struct.unpack("<Iiiiiiiii", data[:36])[1:]
    if hdr != EXPECTED_MFSV:
        raise ValueError(f"Header mismatch: {hdr} != {EXPECTED_MFSV}")

    body_floats = np.frombuffer(data[36:], dtype=np.float32)
    if len(body_floats) != EXPECTED_FLOATS:
        raise ValueError(f"Float count mismatch: {len(body_floats)} != {EXPECTED_FLOATS}")

    shutil.copy2(CHAMPION, BACKUP)
    rng = np.random.default_rng(42)

    # pol_tile: Conv2d(16 -> 8, 1x1) stored as (8, 1, 1, 16) + 8 bias
    pol_tile_w = (rng.normal(0.0, 0.02, size=(POL_K, 16))).astype(np.float32)
    pol_tile_b = np.zeros((POL_K,), dtype=np.float32)

    # pol_card: Linear(64 -> 71*8) + 71*8 bias
    pol_card_w = (rng.normal(0.0, 0.02, size=(71 * POL_K, 64))).astype(np.float32)
    pol_card_b = np.zeros((71 * POL_K,), dtype=np.float32)

    # pol_spec: Linear(64 -> 3) + 3 bias (EndTurn, Draw, Reroll)
    pol_spec_w = (rng.normal(0.0, 0.02, size=(3, 64))).astype(np.float32)
    pol_spec_b = np.zeros((3,), dtype=np.float32)

    # pol_draft: Linear(64 -> 70) + 70 bias
    pol_draft_w = (rng.normal(0.0, 0.02, size=(POL_CARDS, 64))).astype(np.float32)
    pol_draft_b = np.zeros((POL_CARDS,), dtype=np.float32)

    new_hdr = struct.pack("<Iiiiiiiiiii", NEW_MAGIC, *EXPECTED_MFSV, POL_K, POL_CARDS)
    with open(CHAMPION, "wb") as f:
        f.write(new_hdr)
        f.write(np.ascontiguousarray(body_floats, dtype=np.float32).tobytes())
        for arr in (pol_tile_w, pol_tile_b, pol_card_w, pol_card_b, pol_spec_w, pol_spec_b, pol_draft_w, pol_draft_b):
            f.write(np.ascontiguousarray(arr, dtype=np.float32).tobytes())

    print(f"Migrated Gen 87 {CHAMPION} -> MFAZ dual-head! (Backup saved to {BACKUP})")


if __name__ == "__main__":
    migrate()