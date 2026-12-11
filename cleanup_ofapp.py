#!/usr/bin/env python3
"""
Safe, brace-aware dead-code remover for src/ofApp.cpp.
Usage:
  cp src/ofApp.cpp.bak src/ofApp.cpp
  python3 cleanup_ofapp.py src/ofApp.cpp
"""

import argparse
import difflib
import os
import re
import sys


def build_code_mask(src: str) -> list[bool]:
    """Return a list of bools (same len as src): True iff char is real C++ code."""
    n = len(src)
    mask = [True] * n
    i = 0
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            mask[i] = mask[i + 1] = False
            i += 2
            while i < n and src[i] != "\n":
                mask[i] = False
                i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            mask[i] = mask[i + 1] = False
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                mask[i] = False
                i += 1
            if i + 1 < n:
                mask[i] = mask[i + 1] = False
                i += 2
            else:
                i = n
            continue
        if c == "R" and i + 1 < n and src[i + 1] == '"':
            j = i + 2
            while j < n and src[j] not in ("(", "\n"):
                j += 1
            if j < n and src[j] == "(":
                delim = src[i + 2 : j]
                end_tok = ")" + delim + '"'
                end_pos = src.find(end_tok, j + 1)
                if end_pos != -1:
                    stop = end_pos + len(end_tok)
                    for k in range(i, stop):
                        mask[k] = False
                    i = stop
                    continue
        if c in ('"', "'"):
            quote = c
            mask[i] = False
            i += 1
            while i < n:
                mask[i] = False
                if src[i] == "\\":
                    i += 1
                    if i < n:
                        mask[i] = False
                        i += 1
                    continue
                if src[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        i += 1
    return mask


def find_matching_brace(src: str, mask: list[bool], open_idx: int) -> int:
    depth = 0
    n = len(src)
    i = open_idx
    while i < n:
        if mask[i]:
            if src[i] == "{":
                depth += 1
            elif src[i] == "}":
                depth -= 1
                if depth == 0:
                    return i
        i += 1
    return -1


def find_body_open_brace(src: str, mask: list[bool], start_idx: int) -> int:
    """
    Find the '{' that begins a function or if/while/for body, skipping any
    balanced '(...)' parameter/condition list (so '= {}' inside args is ignored).
    """
    n = len(src)
    i = start_idx
    paren_depth = 0
    seen_paren = False
    while i < n:
        if mask[i]:
            ch = src[i]
            if ch == "(":
                paren_depth += 1
                seen_paren = True
            elif ch == ")":
                if paren_depth > 0:
                    paren_depth -= 1
            elif ch == "{" and paren_depth == 0:
                if seen_paren or "{" in src[start_idx : i + 1]:
                    return i
        i += 1
    return -1


def check_brace_balance(src: str) -> tuple[int, int]:
    mask = build_code_mask(src)
    opens = sum(1 for i, ch in enumerate(src) if mask[i] and ch == "{")
    closes = sum(1 for i, ch in enumerate(src) if mask[i] and ch == "}")
    return opens, closes


def extract_func_name(prefix: str) -> str | None:
    m = re.search(r"(?:ofApp::)?([A-Za-z_]\w*)\s*\(", prefix)
    if not m:
        return None
    name = m.group(1)
    if name in ("if", "for", "while", "switch"):
        return None
    return name


def has_live_call(src: str, func_name: str) -> bool:
    mask = build_code_mask(src)
    pat = re.compile(r"\b" + re.escape(func_name) + r"\s*\(")
    for m in pat.finditer(src):
        if mask[m.start()]:
            return True
    return False


def remove_braced_block_by_prefix(
    src: str,
    prefix: str,
    stats: list[str],
    label: str,
    verify_no_calls: bool = False,
) -> str:
    mask = build_code_mask(src)
    pattern = re.compile(r"(?m)^[ \t]*" + re.escape(prefix))
    m = pattern.search(src)
    if not m:
        return src
    start = m.start()

    prev_nl = src.rfind("\n", 0, start)
    if prev_nl != -1:
        line_before_start = src.rfind("\n", 0, prev_nl)
        prev_line = src[line_before_start + 1 : prev_nl].strip()
        if prev_line.startswith("//---") or prev_line == "//":
            start = line_before_start + 1

    brace_idx = find_body_open_brace(src, mask, m.start())
    if brace_idx == -1:
        return src
    end_brace = find_matching_brace(src, mask, brace_idx)
    if end_brace == -1:
        print(f"[WARN] Unmatched brace for {label}", file=sys.stderr)
        return src

    end = end_brace + 1
    while end < len(src) and src[end] in (" ", "\t"):
        end += 1
    if end < len(src) and src[end] == ";":
        end += 1
    if end < len(src) and src[end] == "\r":
        end += 1
    if end < len(src) and src[end] == "\n":
        end += 1

    candidate = src[:start] + src[end:]
    if verify_no_calls:
        fname = extract_func_name(prefix)
        if fname and has_live_call(candidate, fname):
            stats.append(f"Kept {fname} (still referenced)")
            return src

    removed_lines = src[start:end].count("\n")
    stats.append(f"Removed {label} ({removed_lines} lines)")
    return candidate


def remove_exact_span(
    src: str,
    start_anchor: str,
    end_anchor: str,
    stats: list[str],
    label: str,
    replacement: str = "",
) -> str:
    s_idx = src.find(start_anchor)
    if s_idx == -1:
        return src
    e_idx = src.find(end_anchor, s_idx + len(start_anchor))
    if e_idx == -1:
        print(f"[WARN] End anchor not found for {label}", file=sys.stderr)
        return src
    e_end = e_idx + len(end_anchor)
    removed_lines = src[s_idx:e_end].count("\n")
    stats.append(f"Removed {label} ({removed_lines} lines)")
    return src[:s_idx] + replacement + src[e_end:]


def clean_cpp(src: str, strip_harness: bool = False) -> tuple[str, list[str]]:
    stats: list[str] = []

    # ------------------------------------------------------------------
    # 1. Dead blocks inside active functions
    # ------------------------------------------------------------------
    src = remove_braced_block_by_prefix(
        src,
        "if (g_isGameOver && headless && isAIvsAI) {",
        stats,
        "unreachable headless reset block in update()",
    )

    src = remove_braced_block_by_prefix(
        src,
        "if (false && shadowDepthShaderLoaded && shadowFbo.isAllocated()) {",
        stats,
        "disabled shadow depth pass in drawGame()",
    )
    mask = build_code_mask(src)
    true_hdr = re.search(
        r"(?m)^([ \t]*)// Draw blob shadow sprites always[^\n]*\n([ \t]*)if \(true\) \{\n",
        src,
    )
    if true_hdr:
        open_idx = src.find("{", true_hdr.start(2))
        close_idx = find_matching_brace(src, mask, open_idx)
        if close_idx != -1:
            close_line_start = src.rfind("\n", 0, close_idx) + 1
            close_line_end = src.find("\n", close_idx)
            close_line_end = len(src) if close_line_end == -1 else close_line_end + 1
            src = src[: true_hdr.start()] + src[true_hdr.end() : close_line_start] + src[close_line_end:]
            stats.append("Unwrapped redundant `if (true)` in drawGame()")

    # Dead outline & text-baking sections inside rebuildCardSpriteSheetFromTemplate()
    src = remove_exact_span(
        src,
        "\tCardTemplateLayout outlineLayout;\n",
        "\tint sheetW = 0;\n",
        stats,
        "dead outlineLayout block in rebuildCardSpriteSheetFromTemplate()",
        replacement="\tint sheetW = 0;\n",
    )
    src = remove_exact_span(
        src,
        "\tconst ofTrueTypeFont & renderTitleFont = titleFont;\n",
        "\t// Preload optional overlay images (artist-provided)\n",
        stats,
        "dead text-scale lambdas in rebuildCardSpriteSheetFromTemplate()",
        replacement="\tg_cardLayout = layout;\n\n\t// Preload optional overlay images (artist-provided)\n",
    )
    src = remove_exact_span(
        src,
        "\t// Always build the pixel-accurate contour outline from the template image for 16px card selection outlines\n",
        "\tbool cacheUpToDate =",
        stats,
        "dead rebuildCardAlphaMaskAndOutline call in rebuildCardSpriteSheetFromTemplate()",
        replacement="\tbool cacheUpToDate =",
    )

    # Dead button/shield placeholder blocks in mouseMoved()
    src = remove_exact_span(
        src,
        '\t// 2. Check for "Clickable" things (Buttons)\n',
        "\tif (currentState != STATE_PAUSED && !(isShowingPileView && pileViewRect.inside(x, y))) {\n",
        stats,
        "dead button hit-test placeholder in mouseMoved()",
        replacement="\tif (currentState != STATE_PAUSED && !(isShowingPileView && pileViewRect.inside(x, y))) {\n",
    )
    src = remove_exact_span(
        src,
        "\t\t\tfloat scale = getUIScaleFromHeight(ofGetHeight());\n\n\t\t\t// A. Check Main Players (P0/P1)\n",
        "\t\t\t// B. Check Minions\n",
        stats,
        "dead checkMainPlayerShields lambda & scale in mouseMoved()",
        replacement="\t\t\t// B. Check Minions\n",
    )

    # Duplicate targeting instruction calls in draw()
    src = remove_exact_span(
        src,
        '\t\t\tif (cardInteractionState == CARD_INTERACTION_STATE_TARGETING && interactingCardType == CARD_DEATH) drawInstructionText("Death: Choose target");\n',
        '\t\t\tif (cardInteractionState == CARD_INTERACTION_STATE_TARGETING && interactingCardType == CARD_FORM_OF_TORTOISE) drawInstructionText("Tortoise Shell Spike: Choose target");\n',
        stats,
        "6 duplicate drawInstructionText lines in draw()",
        replacement="",
    )

    # Unused uiScale in draw() HUD overlay scope ONLY
    src, c_draw_uis = re.subn(
        r"(\t\t\t// Apply global UI scale factor to all HUD overlay metrics\n\t\t\tfloat scale = \(ofGetHeight\(\) / 1080\.0f\) \* g_settingsUIScale;\n)\t\t\tfloat uiScale = getUIScaleFromHeight\(ofGetHeight\(\)\);\n",
        r"\1",
        src,
    )
    if c_draw_uis > 0:
        stats.append("Removed unused uiScale in draw()")

    # Dead aiming block in calculateTargetHighlights()
    src = remove_exact_span(
        src,
        "\t// --- MOUSE HOVER CALCULATION ---\n",
        "\t// --- ITERATE BOARD ---\n",
        stats,
        "unused mouseTile/aimDir block in calculateTargetHighlights()",
        replacement="\t// --- ITERATE BOARD ---\n",
    )
    src = src.replace("\t\t\tfloat distFeet = getFaceToFaceDistance(casterPos, targetPos) * 5.0f;\n", "")

    # Duplicate blocks in cleanupGame()
    src, c_shc = re.subn(
        r"(?:\ts_spellHitCorners\.clear\(\);\n\ts_splashAlpha = 0\.0f;\n\tmemset\(s_splashTiles, 0, sizeof\(s_splashTiles\)\);\n)+",
        "\ts_spellHitCorners.clear();\n\ts_splashAlpha = 0.0f;\n\tmemset(s_splashTiles, 0, sizeof(s_splashTiles));\n",
        src,
    )
    if c_shc > 0:
        stats.append("Collapsed duplicate s_spellHitCorners resets in cleanupGame()")

    src = src.replace("\tg_isSpectator = false;\n\tg_isSpectator = false;\n", "\tg_isSpectator = false;\n")
    src = remove_exact_span(
        src,
        '\ts_isCampaignMode = false;\n\ts_campaignMatchResultProcessed = false;\n\ts_campaignRewardDraftActive = false;\n\ts_campaignRewardPicksLeft = 0;\n\ts_campaignRewardOptions.clear();\n\ts_campaignRewardSelectedIdx = -1;\n\tfor (int i = 0; i < 4; ++i)\n\t\tg_playerCustomSkins[i] = "Wizard";\n\ts_isCampaignMode = false;',
        "s_campaignRewardSelectedIdx = -1;\n",
        stats,
        "duplicate campaign resets in cleanupGame()",
        replacement='\ts_isCampaignMode = false;\n\ts_campaignMatchResultProcessed = false;\n\ts_campaignRewardDraftActive = false;\n\ts_campaignRewardPicksLeft = 0;\n\ts_campaignRewardOptions.clear();\n\ts_campaignRewardSelectedIdx = -1;\n\tfor (int i = 0; i < 4; ++i)\n\t\tg_playerCustomSkins[i] = "Wizard";\n',
    )

    # Duplicate floorTextures loop & unused lambda in applyPixelArtSettings()
    src = remove_exact_span(
        src,
        "\tauto setFilterIfAllocatedImg = [&](ofImage & img, GLint minf, GLint magf) {\n",
        "\tconst GLint minFilter = GL_NEAREST;",
        stats,
        "unused setFilterIfAllocatedImg in applyPixelArtSettings()",
        replacement="\tconst GLint minFilter = GL_NEAREST;",
    )
    src = src.replace(
        "\tfor (auto & ft : floorTextures)\n\t\tsetFilterIfAllocatedTex(ft, minFilter, magFilter);\n\t// keyTextures are pixel art - don't modify (already commented out above)\n",
        "",
    )

    # Leftover debug screenshot in drawDispelUI()
    src = remove_exact_span(
        src,
        "\t// Debug: capture a one-time screenshot of the draft screen to inspect visual issues\n",
        '\tofLogNotice("DraftDebug") << "Saved draft screenshot: " << out;\n\t}\n',
        stats,
        "debug screenshot leftover in drawDispelUI()",
        replacement="",
    )

    # Unused g_uniformBottomTextScale assignment in applyActiveCardSet()
    src, c_ubts = re.subn(
        r"\n[ \t]*if \(titleFont\.isLoaded\(\)\) \{\s*\n[ \t]*g_uniformBottomTextScale = computeUniformBottomTextScale\(titleFont, g_cardLayout\);\s*\n[ \t]*\}",
        "",
        src,
    )
    if c_ubts > 0:
        stats.append("Removed unused g_uniformBottomTextScale call in applyActiveCardSet()")

    # Unused savedGameMusicVolume write in update()
    src, c_sgm = re.subn(
        r"\n[ \t]*if \(g_gameMusic\.isLoaded\(\)\) \{\s*\n[ \t]*savedGameMusicVolume = g_gameMusic\.getVolume\(\);\s*\n[ \t]*\}",
        "",
        src,
    )
    if c_sgm > 0:
        stats.append("Removed unused savedGameMusicVolume write in update()")

    # ------------------------------------------------------------------
    # 2. Remove unused calls BEFORE deleting unused functions
    # ------------------------------------------------------------------
    pre_func_line_patterns = [
        r"^\s*recalcTempLuck\(\);\s*\n",
        r"^\s*updateDraftUiAnimations\(\);\s*\n",
        r"^[ \t]*(?:if \(isMultiplayer\)\s*)?writeLockstepTrace\(.*?\);\s*\\?\n",
    ]
    for pat in pre_func_line_patterns:
        src, count = re.subn(pat, "", src, flags=re.MULTILINE)
        if count > 0:
            stats.append(f"Removed {count} call(s) matching `{pat[:40]}...`")

    # ------------------------------------------------------------------
    # 3. Unused static & ofApp:: functions (verified not called elsewhere)
    # ------------------------------------------------------------------
    unused_function_prefixes = [
        "static std::string makeSavePath(const std::string & p) {",
        "static void writeLockstepTrace(bool isHost, int turn, const std::string & eventStr) {",
        "[[maybe_unused]] static std::pair<int, int> getCardDamageDice(",
        "static std::pair<int, int> getCardDamageDice(",
        "[[maybe_unused]] static std::pair<int, int> getCardSummonDice(",
        "static ofRectangle computeOpaqueBoundsNormalized(",
        "static ofRectangle getOpaqueCardBounds(",
        "static void rebuildCardAlphaMaskAndOutline(",
        "static void drawCardEdgeOutline(",
        "static float bestUniformWrappedTextScale(",
        "static float computeUniformBottomTextScale(",
        "static bool exportFullCardRenderSheet(",
        "ofPixels scalePixelsNearest(",
        "static void drawBookHeaderCentered(",
        "static void drawBookHeaderBaseline(",
        "void ofApp::drawMenuPlaqueButton(",
        "void ofApp::drawMenuPlaquePanel(",
        "void ofApp::drawLobby() {",
        "void ofApp::initGameFromSeed(uint32_t seed) {",
        "void ofApp::initialiseGameStateCommon() {",
        "void ofApp::updateGame() {",
        "void ofApp::applyAmnesiaSelectionLocal(",
        "void ofApp::recalcTempLuck() {",
        "bool ofApp::hasFinishedDiceRollFor(",
        "void ofApp::processWaitingFlags() {",
        "void ofApp::handleCardTargetInput(",
        "void ofApp::handleCardDiceResult(",
        "glm::vec2 ofApp::getCardDisplayUIPosition(",
        "void ofApp::enterTargetingMode(",
        "void ofApp::cancelTargetingMode() {",
        "bool ofApp::hasValidNonSelfTargetForHandIndex(",
        "void ofApp::spawnTracerWithAdjacent(",
        "glm::vec3 ofApp::transformGridToWorld(",
        "int ofApp::getVisualPlayerIndex(",
        "TargetInfo ofApp::computeTargetInfo(",
        "bool ofApp::wouldAffectOtherUnit(",
        "bool ofApp::diceVisualsFinishedAndLinger() const {",
        "void ofApp::drawMenuBackground(",
        "void ofApp::drawMenuTitle(",
        "void ofApp::drawOpponentMenu() {",
        "bool ofApp::checkRayPhysics(",
        "glm::vec2 ofApp::getClosestPointOnLineSegment(",
        "bool ofApp::isOrthogonalPathBlocked(",
        "TargetingType ofApp::stringToTargetingType(",
        "DamageType ofApp::stringToDamageType(",
        "int ofApp::stringToStatusType(",
        "void ofApp::cancelMagicHand() {",
        "void ofApp::applyDraftOptionsFromPool(",
        "void ofApp::onCardPicked(",
        "void ofApp::updateDraftUiAnimations() {",
        "void ofApp::drawTrainMenuUI() {",
        "void ofApp::sendPlaceSummonedBegin(",
        "void ofApp::sendPlaceSummonedMinion(",
        "void ofApp::sendCardActionBegin(",
        "void ofApp::sendActionPacket(",
        "void ofApp::sendMagicHandResolutionPacket(",
        "std::string ofApp::getDeckStateString(",
        "void ofApp::logDeckStates(",
        "int ofApp::resolveDiceRoll(int numDice, int sides) {",
        "void ofApp::recordH2HOutcome(",
    ]

    if strip_harness:
        unused_function_prefixes.extend([
            "bool ofApp::harnessLoadAndPrintChecksum(",
            "void ofApp::harnessAutoAdvanceTurns(",
        ])

    for _ in range(2):
        for pref in unused_function_prefixes:
            src = remove_braced_block_by_prefix(src, pref, stats, pref.rstrip(" ({").strip(), verify_no_calls=True)

    # ------------------------------------------------------------------
    # 4. Unused globals, enums, locals, and warning cleanups
    # ------------------------------------------------------------------
    src = re.sub(r"\n\tBOOK_CLOSING[^\n]*", "", src)

    dead_line_patterns = [
        r"^\s*static std::string makeSavePath\(const std::string & p\);\s*\n",
        r"^\s*static bool g_hasAvailableReplays = false;\s*\n",
        r"^\s*static int s_activeSettingsSlider = 1;\s*\n",
        r"^\s*static ofRectangle settingsInWorldHPBtn;\s*\n",
        r"^\s*static bool s_showingSplashScreen = false;\s*\n",
        r"^\s*static float s_splashStartTime = -1\.0f;\s*\n",
        r"^\s*static ofImage s_splashBg;\s*\n",
        r"^\s*static ofImage s_splashLogo;\s*\n",
        r"^\s*static bool s_splashLoaded = false;\s*\n",
        r"^\s*static std::string g_hoveredButtonId = \"\";\s*\n",
        r"^\s*static float savedGameMusicVolume = 0\.0f;\s*\n",
        r"^\s*static float g_uniformEffectScale = 1\.0f;\s*\n",
        r"^\s*static float g_uniformNameScale = 1\.0f;\s*\n",
        r"^\s*static float g_effectLineSpacing = 0\.88f;\s*\n",
        r"^\s*static ofRectangle g_effectTextRect\(.*?\);\s*\n",
        r"^\s*static float g_uniformAPCostScale = 1\.0f;\s*\n",
        r"^\s*static float g_uniformBottomTextScale = 1\.55f;\s*\n",
        r"^\s*static ofRectangle g_costRect\(.*?\);\s*\n",
        r"^\s*static ofRectangle gCardOpaqueBoundsNormalized\(.*?\);\s*\n",
        r"^\s*static std::vector<unsigned char> gCardAlphaMask;\s*\n",
        r"^\s*static int gCardAlphaMaskWidth = 0;\s*\n",
        r"^\s*static int gCardAlphaMaskHeight = 0;\s*\n",
        r"^\s*static std::vector<ofVec2f> gCardEdgeOutlineNormalized;\s*\n",
        r"^\s*static std::string g_p0_apText_cache = \"0 AP\";\s*\n",
        r"^\s*static std::string g_p1_apText_cache = \"0 AP\";\s*\n",
        r"^\s*if \(!isMultiplayer && gameSuspendedDueToInactivity\) \{ \}\s*\n",
        r"^[ \t]*(?:if \([^\n]*\)\s*)?g_hoveredButtonId = [^\n]*;\s*\n",
        r"^[ \t]*g_p[01]_apText_cache = [^\n]*;\s*\n",
        r"^\s*std::vector<PreviewLabel> previewLabels;\s*\n",
        r"^\s*float smallFontScale = quantizePixelTextScale\(fontScale \* 0\.8f\);\s*\n",
        r"^\s*\(void\)fontScale;\s*\n",
        r"^\s*\(void\)staticUICardWidth;\s*\n",
        r"^\s*\(void\)staticUICardHeight;\s*\n",
        r"^\s*bool isMainPlayerDying = \(mainPlayer && mainPlayer->health <= 6\);\s*\n",
        r"^\s*int focused = glfwGetWindowAttrib\(window, GLFW_FOCUSED\);\s*\n",
        r"^\s*float dstW = std::round\(srcColW \* scaleMultiplier\);\s*\n",
        r"^\s*float healthBarWidth = 214\.0f \* barPixelScale;\s*\n",
        r"^\s*float playedCardReleaseScale = playedCard\.currentScale;\s*\n",
    ]

    for pat in dead_line_patterns:
        new_src, count = re.subn(pat, "", src, flags=re.MULTILINE)
        if count > 0:
            stats.append(f"Removed {count} line(s) matching `{pat[:45]}...`")
            src = new_src

    src = src.replace("if (isMenuContext && !s_showingSplashScreen)", "if (isMenuContext)")
    src, c_hov = re.subn(
        r"\n[ \t]*// Hover sound disabled\s*\n[ \t]*if \(!g_isSecondPass\) \{\s*\n[ \t]*\}",
        "",
        src,
    )
    if c_hov > 0:
        stats.append("Removed empty g_hoveredButtonId reset in draw()")

    src = re.sub(r"\n{4,}", "\n\n\n", src)
    return src, stats


def main() -> int:
    ap = argparse.ArgumentParser(description="Strip dead functions and unused lines from ofApp.cpp")
    ap.add_argument("path", nargs="?", default="src/ofApp.cpp", help="Path to ofApp.cpp")
    ap.add_argument("--dry-run", action="store_true", help="Do not modify files on disk")
    ap.add_argument("--diff", action="store_true", help="Print unified diff")
    ap.add_argument("--strip-harness", action="store_true", help="Also remove harnessLoadAndPrintChecksum / harnessAutoAdvanceTurns")
    args = ap.parse_args()

    if not os.path.isfile(args.path):
        print(f"Error: file not found: {args.path}", file=sys.stderr)
        return 1

    with open(args.path, "r", encoding="utf-8") as f:
        original = f.read()

    orig_opens, orig_closes = check_brace_balance(original)
    if orig_opens != orig_closes:
        print(f"Warning: original file has unbalanced braces ({orig_opens} '{{' vs {orig_closes} '}}')", file=sys.stderr)

    cleaned, stats = clean_cpp(original, strip_harness=args.strip_harness)

    new_opens, new_closes = check_brace_balance(cleaned)
    if (new_opens - new_closes) != (orig_opens - orig_closes):
        print(
            f"ABORTED: Brace balance changed! Before: ({orig_opens}, {orig_closes}) -> After: ({new_opens}, {new_closes})",
            file=sys.stderr,
        )
        return 2

    orig_lines = original.count("\n") + 1
    new_lines = cleaned.count("\n") + 1
    print(f"Lines: {orig_lines} -> {new_lines} (removed {orig_lines - new_lines} lines)")
    for s in stats:
        print(f"  - {s}")

    if args.diff:
        diff = difflib.unified_diff(
            original.splitlines(keepends=True),
            cleaned.splitlines(keepends=True),
            fromfile=args.path + " (before)",
            tofile=args.path + " (after)",
        )
        sys.stdout.writelines(diff)

    if not args.dry_run:
        bak_path = args.path + ".bak"
        if not os.path.exists(bak_path):
            with open(bak_path, "w", encoding="utf-8", newline="") as f:
                f.write(original)
            print(f"Backup created at {bak_path}")
        with open(args.path, "w", encoding="utf-8", newline="") as f:
            f.write(cleaned)
        print(f"Saved cleaned file to {args.path}")

    return 0


if __name__ == "__main__":
    sys.exit(main())