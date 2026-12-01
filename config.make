# OF_SHARED_MAKEFILE
# This file is included by the main Makefile.

APPNAME = MageFight
# ---------------------------------------------------------------------------
# CORE SETTINGS
# ---------------------------------------------------------------------------
OF_GL_PROGRAMMABLE_RENDERER = 1
OPTIMIZATION_CFLAGS = -O3

# ---------------------------------------------------------------------------
# STEAMWORKS SDK & HARDWARE OPTIMIZATIONS
# ---------------------------------------------------------------------------
USER_INCLUDE_PATHS = libs/steam/include
PROJECT_CXXFLAGS += -Ilibs/steam/include
USER_CXXFLAGS += -Ilibs/steam/include

# Add -march=native here so GCC fully vectorizes convolutional loops for your 9800X3D
USER_CFLAGS += -Ilibs/steam/include -march=native -funroll-loops

# ---------------------------------------------------------------------------
# OS-SPECIFIC LINKING
# ---------------------------------------------------------------------------
ifeq ($(OS),Windows_NT)
    # ==========================================
    # WINDOWS (GitHub Actions / MSYS2)
    # ==========================================
    # Link to the dynamically forged GCC libraries we are about to create!
    PROJECT_LDFLAGS += -Lbin -lsteam_api64 -lfmod
    PROJECT_LDFLAGS += -lzmq

else
    # ==========================================
    # LINUX (Your Bazzite Machine)
    # ==========================================
    PROJECT_LDFLAGS += -lzmq
    PROJECT_LDFLAGS += -Llibs/steam/lib -lsteam_api
    PROJECT_LDFLAGS += -Wl,-rpath=./libs/steam/lib
    PROJECT_LDFLAGS += -Wl,-rpath-link,/usr/lib
    PROJECT_LDFLAGS += -lraw

    # NOTE: FMOD is automatically linked by openFrameworks' native auto-scanner on Linux.
    # Do not add manual FMOD paths here!
endif