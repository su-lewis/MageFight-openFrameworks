# OF_SHARED_MAKEFILE
# This file is included by the main Makefile.

APPNAME = MageFight
# ---------------------------------------------------------------------------
# CORE SETTINGS
# ---------------------------------------------------------------------------
OF_GL_PROGRAMMABLE_RENDERER = 1
PROJECT_OPTIMIZATION_CFLAGS_RELEASE = -O3

# ---------------------------------------------------------------------------
# STEAMWORKS SDK & HARDWARE OPTIMIZATIONS
# ---------------------------------------------------------------------------
USER_INCLUDE_PATHS = libs/steam/include
PROJECT_CXXFLAGS += -Ilibs/steam/include
USER_CXXFLAGS += -Ilibs/steam/include
USER_CFLAGS += -Ilibs/steam/include

# ---------------------------------------------------------------------------
# OS-SPECIFIC LINKING & CPU FLAGS
# ---------------------------------------------------------------------------
ifeq ($(OS),Windows_NT)
    # ==========================================
    # WINDOWS (GitHub Actions / Any PC / Laptop)
    # ==========================================
    # Portable AVX2 + FMA baseline (requires Haswell / Excavator or newer)
    USER_CFLAGS += -mavx2 -mfma
    USER_CXXFLAGS += -mavx2 -mfma

    PROJECT_LDFLAGS += -Lbin -lsteam_api64 -lfmod
    PROJECT_LDFLAGS += -lzmq
    PROJECT_LDFLAGS += -lbcrypt
    PROJECT_LDFLAGS += -Wl,--subsystem,windows

else
    # ==========================================
    # LINUX (Your Local 9800X3D Machine)
    # ==========================================
    USER_CFLAGS += -march=native -funroll-loops
    USER_CXXFLAGS += -march=native -funroll-loops

    PROJECT_LDFLAGS += -lzmq
    PROJECT_LDFLAGS += -Llibs/steam/lib -lsteam_api
    PROJECT_LDFLAGS += -Wl,-rpath=./libs/steam/lib
    PROJECT_LDFLAGS += -Wl,-rpath-link,/usr/lib
    PROJECT_LDFLAGS += -lraw
endif
