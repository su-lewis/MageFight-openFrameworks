#include "ofApp.h"
#include "ofAppNoWindow.h" // Required for Headless Mode
#include "ofMain.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
	#include <windows.h>

static LONG WINAPI mageFightUnhandledException(EXCEPTION_POINTERS * ep) {
	if (ep && ep->ExceptionRecord) {
		HMODULE mod = nullptr;
		char modPath[MAX_PATH] = "unknown";
		if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				(LPCSTR)ep->ExceptionRecord->ExceptionAddress, &mod)
			&& mod) {
			GetModuleFileNameA(mod, modPath, MAX_PATH);
		}
		uintptr_t offset = mod ? ((uintptr_t)ep->ExceptionRecord->ExceptionAddress - (uintptr_t)mod) : 0;

		if (FILE * f = std::fopen("crash.log", "w")) {
			std::fprintf(f, "Exception 0x%08lX at %p (module: %s + 0x%llX)\n",
				ep->ExceptionRecord->ExceptionCode,
				ep->ExceptionRecord->ExceptionAddress,
				modPath,
				(unsigned long long)offset);
			std::fclose(f);
		}

		std::fprintf(stderr, "Exception 0x%08lX at %p (module: %s + 0x%llX)\n",
			ep->ExceptionRecord->ExceptionCode,
			ep->ExceptionRecord->ExceptionAddress,
			modPath,
			(unsigned long long)offset);
		std::fflush(stderr);
	}
	return EXCEPTION_EXECUTE_HANDLER;
}
#endif

int main(int argc, char * argv[]) {
#if defined(_WIN32)
	SetUnhandledExceptionFilter(mageFightUnhandledException);

	// Ensure high-DPI scaling doesn't letterbox or offset coordinates under Windows & Proton
	SetProcessDPIAware();

	// Ensure CWD is the executable's directory (handles Steam launch working-dir mismatches)
	char exePath[MAX_PATH] = { 0 };
	if (GetModuleFileNameA(nullptr, exePath, MAX_PATH) > 0) {
		if (char * lastSlash = std::strrchr(exePath, '\\')) {
			*lastSlash = '\0';
			SetCurrentDirectoryA(exePath);
		}
	}

	// Attach to parent console if run from cmd/powershell so errors & logs are visible
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		freopen("CONOUT$", "w", stdout);
		freopen("CONOUT$", "w", stderr);
	}
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	std::setvbuf(stderr, nullptr, _IONBF, 0);
#else
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif

	// 1. Check if we are running in Headless Mode
	bool headless = (std::getenv("MAGEFIGHT_HEADLESS") != nullptr);

	if (headless) {
		ofAppNoWindow window;
		ofSetupOpenGL(&window, 1024, 768, OF_WINDOW);
		ofRunApp(new ofApp());
		return 0;
	}

	ofLogToConsole();
	ofSetLogLevel(OF_LOG_NOTICE);

	// 2. Window Initialization (OpenGL 3.2+ Programmable Renderer for GLSL #version 150 shaders)
	ofGLFWWindowSettings settings;
	settings.setGLVersion(3, 2);
	settings.setSize(1280, 720);
	settings.windowMode = OF_WINDOW;
	settings.title = "Mage Fight";
	auto window = ofCreateWindow(settings);
	if (!window) {
		ofLogError("Main") << "Failed to create GLFW OpenGL 3.2 window.";
		return 1;
	}

	// 3. Checksum Harness Logic
	bool checksumHarness = false;
	const char * envHarness = getenv("MAGEFIGHT_CHECKSUM_HARNESS");
	if (envHarness && std::string(envHarness) == "1") checksumHarness = true;
	for (int i = 0; i < argc; ++i) {
		if (std::string(argv[i]) == "--checksum-harness") checksumHarness = true;
	}

	if (checksumHarness) {
		ofApp * app = new ofApp();
		app->setup();
		std::vector<std::string> candidates = { "autosave.json", "../Saves/autosave.json", "../autosave.json" };
		bool anyLoaded = false;
		for (const auto & path : candidates) {
			if (app->harnessLoadAndPrintChecksum(path)) anyLoaded = true;
		}
		const char * envScript = getenv("MAGEFIGHT_CHECKSUM_HARNESS_SCRIPT");
		if (envScript && std::string(envScript) == "1" && anyLoaded) {
			app->harnessAutoAdvanceTurns(4);
			long long chk = app->calculateChecksum();
			std::cout << "After scripted advances checksum=" << chk << std::endl;
		}
		delete app;
		return 0;
	}

	// 4. Run Normal App
	auto app = std::make_shared<ofApp>();
	ofRunApp(window, app);
	return ofRunMainLoop();
}